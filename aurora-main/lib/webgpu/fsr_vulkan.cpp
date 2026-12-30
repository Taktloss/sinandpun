// Temporal AMD FSR for the Vulkan renderer on Linux (docs/LINUX.md). Built instead of dlss.cpp / dlss_stub.cpp.
//
// Same design as the Direct3D 12 path in dlss.cpp: Dawn owns its Vulkan device, the upscaler runs on a second device on
// the same GPU. Colour, depth, motion and the output are images of the second device whose memory Dawn imports
// (SharedTextureMemoryOpaqueFD); sync file descriptors order the two devices on the GPU (SharedFenceSyncFD). The
// upscaler itself is a module loaded from the game's folder (extern/fsr_vulkan/upscaler_module.h). When anything is
// missing or fails, the caller runs FSR 1.
#include "dlss.hpp"
#include "motion_flow.hpp"

#define VK_NO_PROTOTYPES
#include "../../extern/fsr_vulkan/upscaler_module.h"

#include <SDL3/SDL_filesystem.h>

#include <dlfcn.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

using namespace std::string_view_literals;

namespace aurora::webgpu::dlss {

// ---- frame generation and DLSS: Windows only --------------------------------------------------------------------
void set_fg(bool) noexcept {}
bool fg_marker(uint64_t, unsigned) noexcept { return false; }
void fg_render_frame(uint64_t) noexcept {}
bool fg_sleep(uint64_t) noexcept { return false; }
bool fg_active() noexcept { return false; }
void capture_fg(wgpu::CommandEncoder&, const wgpu::Texture&, void*) noexcept {}
wgpu::Texture fg_target(unsigned, unsigned, wgpu::TextureFormat) { return {}; }
void present_fg(bool) noexcept {}
void set_motion_vectors_enabled(bool) noexcept {}
bool ready() noexcept { return false; }
bool probing() noexcept { return false; }
Status status() {
  Status s;
  s.state = State::Unavailable;
  s.reason = "NVIDIA DLSS needs Windows and the Direct3D 12 backend";
  return s;
}

// ---- modes / logging / jitter (as in dlss.cpp) ------------------------------------------------------------------
const char* mode_name(Mode mode) noexcept {
  switch (mode) {
  case Mode::UltraPerformance: return "Ultra Performance";
  case Mode::Performance: return "Performance";
  case Mode::Balanced: return "Balanced";
  case Mode::Quality: return "Quality";
  case Mode::DLAA: return "DLAA";
  default: return "Off";
  }
}

float mode_scale_factor(Mode mode) noexcept {
  switch (mode) {
  case Mode::UltraPerformance: return 3.0f;
  case Mode::Performance: return 2.0f;
  case Mode::Balanced: return 1.0f / 0.58f;
  case Mode::Quality: return 1.5f;
  default: return 1.0f;
  }
}

Mode mode_for_scale_factor(float s) noexcept {
  if (s <= 1.05f) return Mode::DLAA;
  if (s < 1.6f) return Mode::Quality;
  if (s < 1.86f) return Mode::Balanced;
  if (s < 2.5f) return Mode::Performance;
  return Mode::UltraPerformance;
}

namespace {
std::atomic<LogFn> g_logFn{nullptr};
std::atomic<bool> g_jitterEnabled{false};
std::atomic<bool> g_constantMotion{false};
std::atomic<float> g_constantMotionX{0.f}, g_constantMotionY{0.f};
std::atomic<uint32_t> g_phaseCount{8};
uint64_t g_jitterCounter = 0;
float g_currentJitter[2] = {0.f, 0.f};
float g_nativeJitter[2] = {0.f, 0.f};

float halton(uint32_t index, uint32_t base) noexcept {
  float f = 1.f, r = 0.f;
  for (uint32_t i = index; i > 0; i /= base) {
    f /= static_cast<float>(base);
    r += f * static_cast<float>(i % base);
  }
  return r;
}

void logf(int level, const char* fmt, ...) noexcept __attribute__((format(printf, 2, 3)));
void logf(int level, const char* fmt, ...) noexcept {
  char buffer[512];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buffer, sizeof buffer, fmt, args);
  va_end(args);
  log(level, buffer);
}
} // namespace

void set_log(LogFn fn) noexcept { g_logFn.store(fn); }

void log(int level, const char* message) noexcept {
  if (const auto fn = g_logFn.load()) {
    fn(level, message);
  } else {
    fprintf(stderr, "[fsr %d] %s\n", level, message);
  }
}

void debug_constant_motion(bool enabled, float x, float y) noexcept {
  g_constantMotionX.store(x);
  g_constantMotionY.store(y);
  g_constantMotion.store(enabled);
}

void set_jitter_enabled(bool enabled, uint32_t renderWidth, uint32_t outputWidth) noexcept {
  g_jitterEnabled.store(enabled);
  if (renderWidth > 0 && outputWidth > 0) {
    const float ratio = static_cast<float>(outputWidth) / static_cast<float>(renderWidth);
    g_phaseCount.store(std::clamp(static_cast<uint32_t>(8.f * ratio * ratio), 8u, 128u));
  }
}

void advance_jitter(bool interpolatedSlot) noexcept {
  if (!g_jitterEnabled.load()) {
    g_currentJitter[0] = g_currentJitter[1] = 0.f;
    if (!interpolatedSlot) g_nativeJitter[0] = g_nativeJitter[1] = 0.f;
    return;
  }
  const uint32_t phase = static_cast<uint32_t>(g_jitterCounter++ % g_phaseCount.load()) + 1;
  g_currentJitter[0] = halton(phase, 2) - 0.5f;
  g_currentJitter[1] = halton(phase, 3) - 0.5f;
  if (!interpolatedSlot) {
    g_nativeJitter[0] = g_currentJitter[0];
    g_nativeJitter[1] = g_currentJitter[1];
  }
}

void restore_native_jitter() noexcept {
  g_currentJitter[0] = g_nativeJitter[0];
  g_currentJitter[1] = g_nativeJitter[1];
}

void current_jitter(float& x, float& y) noexcept {
  x = g_currentJitter[0];
  y = g_currentJitter[1];
}

// ---- second Vulkan device ---------------------------------------------------------------------------------------
namespace {
#define SIN_VK_INSTANCE_FUNCTIONS(X)                                                                                   \
  X(DestroyInstance) X(EnumeratePhysicalDevices) X(GetPhysicalDeviceProperties) X(GetPhysicalDeviceFeatures2)          \
  X(GetPhysicalDeviceQueueFamilyProperties) X(GetPhysicalDeviceMemoryProperties)                                       \
  X(EnumerateDeviceExtensionProperties) X(CreateDevice) X(GetDeviceProcAddr)
#define SIN_VK_DEVICE_FUNCTIONS(X)                                                                                     \
  X(DestroyDevice) X(GetDeviceQueue) X(DeviceWaitIdle) X(QueueSubmit) X(CreateCommandPool) X(DestroyCommandPool)       \
  X(ResetCommandPool) X(AllocateCommandBuffers) X(BeginCommandBuffer) X(EndCommandBuffer) X(CmdPipelineBarrier)        \
  X(CreateFence) X(DestroyFence) X(WaitForFences) X(ResetFences) X(CreateSemaphore) X(DestroySemaphore)                \
  X(ImportSemaphoreFdKHR) X(GetSemaphoreFdKHR) X(GetMemoryFdKHR) X(CreateImage) X(DestroyImage)                        \
  X(GetImageMemoryRequirements) X(AllocateMemory) X(FreeMemory) X(BindImageMemory) X(CreateQueryPool)                  \
  X(DestroyQueryPool) X(CmdResetQueryPool) X(CmdWriteTimestamp) X(GetQueryPoolResults)

struct VulkanFunctions {
#define SIN_VK_DECLARE(name) PFN_vk##name name = nullptr;
  SIN_VK_INSTANCE_FUNCTIONS(SIN_VK_DECLARE)
  SIN_VK_DEVICE_FUNCTIONS(SIN_VK_DECLARE)
#undef SIN_VK_DECLARE
} vk;

struct Module {
  void* handle = nullptr;
  PFN_sinUpscalerCreate create = nullptr;
  PFN_sinUpscalerDispatch dispatch = nullptr;
  PFN_sinUpscalerDestroy destroy = nullptr;
  std::string name;
};

constexpr uint32_t kSlots = 3;
struct Slot {
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer commands = VK_NULL_HANDLE;
  VkFence fence = VK_NULL_HANDLE;
  VkSemaphore done = VK_NULL_HANDLE;
  std::vector<VkSemaphore> waits; // reused; each frame imports Dawn's sync files into them
  bool pending = false;
};

struct Runtime {
  std::atomic<bool> available{false};
  std::thread initThread;
  wgpu::Device dawn;
  wgpu::Queue dawnQueue;
  void* loader = nullptr;
  PFN_vkGetInstanceProcAddr getInstanceProcAddr = nullptr;
  VkInstance instance = VK_NULL_HANDLE;
  VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties memory{};
  VkDevice device = VK_NULL_HANDLE;
  VkQueue queue = VK_NULL_HANDLE;
  uint32_t queueFamily = 0;
  bool shaderFloat16 = false;
  float timestampPeriod = 0.f;
  VkQueryPool timestamps = VK_NULL_HANDLE; // only with AURORA_FSR_TIMING
  double gpuMs = 0.0;
  uint32_t gpuSamples = 0;
  Slot slots[kSlots];
  uint32_t frameIndex = 0;
  wgpu::SharedFence done; // the last upscaler submission, for Dawn to wait on
  Module fsr3;
  Module fsr4; // empty without the library, on GPUs that lack its features, and after it failed to start
  std::atomic<bool> fsr4Available{false};
  std::atomic<int> version{0}; // set_fsr_version()
  ~Runtime() {
    if (initThread.joinable()) initThread.join(); // shutdown() normally joins it
  }
} g_rt;

void unload(Module& module) {
  if (module.handle) dlclose(module.handle);
  module = {};
}

bool load(Module& module, const char* file) {
  const char* base = SDL_GetBasePath();
  const std::string path = std::string(base ? base : "./") + file;
  module.handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (!module.handle) {
    logf(0, "%s", dlerror());
    return false;
  }
  const auto name = reinterpret_cast<PFN_sinUpscalerName>(dlsym(module.handle, "sinUpscalerName"));
  module.create = reinterpret_cast<PFN_sinUpscalerCreate>(dlsym(module.handle, "sinUpscalerCreate"));
  module.dispatch = reinterpret_cast<PFN_sinUpscalerDispatch>(dlsym(module.handle, "sinUpscalerDispatch"));
  module.destroy = reinterpret_cast<PFN_sinUpscalerDestroy>(dlsym(module.handle, "sinUpscalerDestroy"));
  if (!name || !module.create || !module.dispatch || !module.destroy) {
    unload(module);
    return false;
  }
  module.name = name();
  return true;
}

// Returns why it failed, or null.
const char* create_device(uint32_t vendorId, uint32_t deviceId) {
  g_rt.loader = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
  if (!g_rt.loader) return "libvulkan.so.1 is missing";
  g_rt.getInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(g_rt.loader, "vkGetInstanceProcAddr"));
  if (!g_rt.getInstanceProcAddr) return "libvulkan.so.1 is unusable";
  const auto createInstance = reinterpret_cast<PFN_vkCreateInstance>(g_rt.getInstanceProcAddr(nullptr, "vkCreateInstance"));
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "sinandpun upscaler";
  app.apiVersion = VK_API_VERSION_1_3; // FSR 4 needs 1.3; a 1.2 device is enough for FSR 3
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  if (!createInstance || createInstance(&ici, nullptr, &g_rt.instance) != VK_SUCCESS) return "no Vulkan 1.2 instance";
#define SIN_VK_LOAD(name)                                                                                              \
  vk.name = reinterpret_cast<PFN_vk##name>(g_rt.getInstanceProcAddr(g_rt.instance, "vk" #name));                       \
  if (!vk.name) return "missing vk" #name;
  SIN_VK_INSTANCE_FUNCTIONS(SIN_VK_LOAD)
#undef SIN_VK_LOAD

  uint32_t count = 0;
  vk.EnumeratePhysicalDevices(g_rt.instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vk.EnumeratePhysicalDevices(g_rt.instance, &count, devices.data());
  VkPhysicalDeviceProperties properties{};
  for (const auto device : devices) {
    vk.GetPhysicalDeviceProperties(device, &properties);
    if (properties.vendorID == vendorId && properties.deviceID == deviceId && properties.apiVersion >= VK_API_VERSION_1_2) {
      g_rt.physicalDevice = device;
      break;
    }
  }
  if (!g_rt.physicalDevice) return "the renderer's GPU was not found or lacks Vulkan 1.2";
  g_rt.timestampPeriod = properties.limits.timestampPeriod;
  vk.GetPhysicalDeviceMemoryProperties(g_rt.physicalDevice, &g_rt.memory);

  std::vector<const char*> extensions = {VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME};
  vk.EnumerateDeviceExtensionProperties(g_rt.physicalDevice, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> supportedExtensions(count);
  vk.EnumerateDeviceExtensionProperties(g_rt.physicalDevice, nullptr, &count, supportedExtensions.data());
  const auto supported = [&](std::string_view name) {
    return std::ranges::any_of(supportedExtensions, [&](const auto& e) { return e.extensionName == name; });
  };
  if (!std::ranges::all_of(extensions, supported)) return "the driver cannot share memory and semaphores";

  vk.GetPhysicalDeviceQueueFamilyProperties(g_rt.physicalDevice, &count, nullptr);
  std::vector<VkQueueFamilyProperties> families(count);
  vk.GetPhysicalDeviceQueueFamilyProperties(g_rt.physicalDevice, &count, families.data());
  constexpr VkQueueFlags wantedQueue = VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT;
  const auto family = std::ranges::find_if(families, [](const auto& f) { return (f.queueFlags & wantedQueue) == wantedQueue; });
  if (family == families.end()) return "no graphics and compute queue";
  g_rt.queueFamily = static_cast<uint32_t>(family - families.begin());

  VkPhysicalDeviceVulkan12Features features12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
  VkPhysicalDeviceFeatures2 features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  features.pNext = &features12;
  // What FSR 4 can use: the FP8 network wants the cooperative matrices, the INT8 ones the dot products and derivatives.
  VkPhysicalDeviceVulkan11Features features11{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES};
  VkPhysicalDeviceVulkan13Features features13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceCooperativeMatrixFeaturesKHR matrix{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR};
  VkPhysicalDeviceShaderFloat8FeaturesEXT float8{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT};
  VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR derivatives{
      VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR};
  const bool fsr4 = g_rt.fsr4.handle && properties.apiVersion >= VK_API_VERSION_1_3;
  if (fsr4) {
    features12.pNext = &features11;
    features11.pNext = &features13;
    void** next = &features13.pNext;
    const auto extend = [&](const char* name, auto& feature) {
      if (!supported(name)) return;
      extensions.push_back(name);
      *next = &feature;
      next = &feature.pNext;
    };
    extend(VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME, matrix);
    extend(VK_EXT_SHADER_FLOAT8_EXTENSION_NAME, float8);
    extend(VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME, derivatives);
  }
  vk.GetPhysicalDeviceFeatures2(g_rt.physicalDevice, &features);
  g_rt.shaderFloat16 = features12.shaderFloat16 && features.features.shaderInt16;

  // Enable what is needed and supported, nothing else.
  const auto have = features.features;
  features.features = {};
  features.features.shaderInt16 = fsr4 ? have.shaderInt16 : g_rt.shaderFloat16;
  const auto have12 = features12;
  features12 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, have12.pNext};
  features12.shaderFloat16 = fsr4 ? have12.shaderFloat16 : g_rt.shaderFloat16;
  if (fsr4) {
    features.features.shaderStorageImageWriteWithoutFormat = have.shaderStorageImageWriteWithoutFormat;
    features.features.shaderStorageImageExtendedFormats = have.shaderStorageImageExtendedFormats;
    features12.shaderInt8 = have12.shaderInt8;
    features12.vulkanMemoryModel = have12.vulkanMemoryModel;
    const auto have11 = features11;
    features11 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES, have11.pNext};
    features11.storageBuffer16BitAccess = have11.storageBuffer16BitAccess;
    features11.variablePointersStorageBuffer = have11.variablePointersStorageBuffer;
    features11.variablePointers = have11.variablePointers;
    const auto have13 = features13;
    features13 = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, have13.pNext};
    features13.subgroupSizeControl = have13.subgroupSizeControl;
    features13.shaderIntegerDotProduct = have13.shaderIntegerDotProduct;
    matrix.cooperativeMatrixRobustBufferAccess = VK_FALSE;
    derivatives.computeDerivativeGroupQuads = VK_FALSE;
  }

  const float priority = 1.f;
  VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  qci.queueFamilyIndex = g_rt.queueFamily;
  qci.queueCount = 1;
  qci.pQueuePriorities = &priority;
  VkDeviceCreateInfo dci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  dci.pNext = &features;
  dci.queueCreateInfoCount = 1;
  dci.pQueueCreateInfos = &qci;
  dci.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
  dci.ppEnabledExtensionNames = extensions.data();
  if (vk.CreateDevice(g_rt.physicalDevice, &dci, nullptr, &g_rt.device) != VK_SUCCESS) return "second Vulkan device failed";
#define SIN_VK_LOAD(name)                                                                                              \
  vk.name = reinterpret_cast<PFN_vk##name>(vk.GetDeviceProcAddr(g_rt.device, "vk" #name));                             \
  if (!vk.name) return "missing vk" #name;
  SIN_VK_DEVICE_FUNCTIONS(SIN_VK_LOAD)
#undef SIN_VK_LOAD
  vk.GetDeviceQueue(g_rt.device, g_rt.queueFamily, 0, &g_rt.queue);

  for (auto& slot : g_rt.slots) {
    VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = g_rt.queueFamily;
    if (vk.CreateCommandPool(g_rt.device, &pool, nullptr, &slot.pool) != VK_SUCCESS) return "command pool creation failed";
    VkCommandBufferAllocateInfo allocate{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocate.commandPool = slot.pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkExportSemaphoreCreateInfo exportable{VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO};
    exportable.handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    semaphore.pNext = &exportable;
    if (vk.AllocateCommandBuffers(g_rt.device, &allocate, &slot.commands) != VK_SUCCESS ||
        vk.CreateFence(g_rt.device, &fence, nullptr, &slot.fence) != VK_SUCCESS ||
        vk.CreateSemaphore(g_rt.device, &semaphore, nullptr, &slot.done) != VK_SUCCESS)
      return "command buffer creation failed";
  }
  if (std::getenv("AURORA_FSR_TIMING") && family->timestampValidBits) {
    VkQueryPoolCreateInfo query{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    query.queryType = VK_QUERY_TYPE_TIMESTAMP;
    query.queryCount = 2 * kSlots;
    vk.CreateQueryPool(g_rt.device, &query, nullptr, &g_rt.timestamps);
  }
  return nullptr;
}

void destroy_device() noexcept {
  if (g_rt.device && vk.DestroyDevice) {
    for (auto& slot : g_rt.slots) {
      for (const auto semaphore : slot.waits) vk.DestroySemaphore(g_rt.device, semaphore, nullptr);
      if (slot.done) vk.DestroySemaphore(g_rt.device, slot.done, nullptr);
      if (slot.fence) vk.DestroyFence(g_rt.device, slot.fence, nullptr);
      if (slot.pool) vk.DestroyCommandPool(g_rt.device, slot.pool, nullptr);
      slot = {};
    }
    if (g_rt.timestamps) vk.DestroyQueryPool(g_rt.device, g_rt.timestamps, nullptr);
    vk.DestroyDevice(g_rt.device, nullptr);
  }
  if (g_rt.instance && vk.DestroyInstance) vk.DestroyInstance(g_rt.instance, nullptr);
  if (g_rt.loader) dlclose(g_rt.loader);
  g_rt.timestamps = VK_NULL_HANDLE;
  g_rt.device = VK_NULL_HANDLE;
  g_rt.physicalDevice = VK_NULL_HANDLE;
  g_rt.instance = VK_NULL_HANDLE;
  g_rt.loader = nullptr;
  vk = {};
}

// ---- Dawn side pipelines (as in dlss.cpp) -----------------------------------------------------------------------
constexpr std::string_view kVertexShader = R"(
@vertex fn vs_main(@builtin(vertex_index) idx: u32) -> @builtin(position) vec4f {
    var q = array<vec2f,3>(vec2f(-1,1), vec2f(-1,-3), vec2f(3,1));
    return vec4f(q[idx], 0, 1);
}
struct Params { a: vec4f, b: vec4f };
@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var<uniform> u: Params;
fn ld(p: vec2i) -> vec4f { return textureLoad(src, clamp(p, vec2i(0), vec2i(textureDimensions(src)) - 1), 0); }
)"sv;

constexpr std::string_view kColorShader = R"(
@fragment fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f { return vec4f(ld(vec2i(p.xy)).rgb, 1.0 + 0.0 * u.a.x); }
)"sv;

// a = the game's display rectangle in the depth buffer (origin, scale), b.x = 1 for reversed depth
constexpr std::string_view kDepthShader = R"(
@fragment fn fs_main(@builtin(position) p: vec4f) -> @location(0) f32 {
    let z = ld(vec2i(u.a.xy + p.xy * u.a.zw)).r;
    return select(z, 1.0 - z, u.b.x > 0.0);
}
)"sv;

// a = display rectangle, b.x = weight of the previously presented interpolated frame
constexpr std::string_view kVelocityShader = R"(
@fragment fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec2f {
    let velocity = ld(vec2i(u.a.xy + p.xy * u.a.zw));
    let t = u.b.x;
    let prior = (1.0 - t) * velocity.z;
    let fraction = select(1.0, prior / max(0.00001, prior + t), t > 0.0);
    return velocity.xy * fraction / u.a.zw;
}
)"sv;

// Contrast adaptive sharpening (the published CAS algorithm: weights from local min/max, cross pattern), a.x = 0..1, 0 = off.
// FSR 3 leaves black specks in the outermost pixels, where it has neither history nor enough samples: repeat the next ones.
constexpr std::string_view kSharpenShader = R"(
@fragment fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    let p = clamp(vec2i(pos.xy), vec2i(2), vec2i(textureDimensions(src)) - 3);
    let e = ld(p).rgb;
    if (u.a.x <= 0.0) { return vec4f(e, 1.0); }
    let b = ld(p + vec2i(0, -1)).rgb;
    let d = ld(p + vec2i(-1, 0)).rgb;
    let f = ld(p + vec2i(1, 0)).rgb;
    let h = ld(p + vec2i(0, 1)).rgb;
    let mn = min(min(min(d, e), min(f, b)), h);
    let mx = max(max(max(d, e), max(f, b)), h);
    let amp = sqrt(clamp(min(mn, vec3f(1.0) - mx) / max(mx, vec3f(1e-4)), vec3f(0.0), vec3f(1.0)));
    let w = amp * (-1.0 / mix(8.0, 5.0, clamp(u.a.x, 0.0, 1.0)));
    return vec4f(clamp((w * (b + d + f + h) + e) / (vec3f(1.0) + 4.0 * w), vec3f(0.0), vec3f(1.0)), 1.0);
}
)"sv;

using Params = std::array<float, 8>;

// A full-screen pass from one texture and eight floats. The bind group and the buffer change only when their input does.
struct Pass {
  const char* label = nullptr;
  wgpu::RenderPipeline pipeline;
  wgpu::Buffer uniform;
  wgpu::TextureView source;
  wgpu::BindGroup group;
  Params params{};
  bool written = false;

  bool init(const wgpu::BindGroupLayout& layout, std::string_view code, wgpu::TextureFormat format, const char* name) {
    label = name;
    const std::string text = std::string(kVertexShader) + std::string(code);
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = std::string_view(text);
    const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = label};
    const auto module = g_rt.dawn.CreateShaderModule(&md);
    const wgpu::PipelineLayoutDescriptor pl{.bindGroupLayoutCount = 1, .bindGroupLayouts = &layout};
    const wgpu::ColorTargetState target{.format = format, .writeMask = wgpu::ColorWriteMask::All};
    const wgpu::FragmentState fragment{.module = module, .entryPoint = "fs_main", .targetCount = 1, .targets = &target};
    const wgpu::RenderPipelineDescriptor d{
        .label = label,
        .layout = g_rt.dawn.CreatePipelineLayout(&pl),
        .vertex = wgpu::VertexState{.module = module, .entryPoint = "vs_main"},
        .primitive = wgpu::PrimitiveState{.topology = wgpu::PrimitiveTopology::TriangleList},
        .multisample = wgpu::MultisampleState{.count = 1, .mask = UINT32_MAX},
        .fragment = &fragment,
    };
    pipeline = g_rt.dawn.CreateRenderPipeline(&d);
    const wgpu::BufferDescriptor bd{.label = label, .usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, .size = sizeof(Params)};
    uniform = g_rt.dawn.CreateBuffer(&bd);
    return pipeline && uniform;
  }

  // Without a source the target is only cleared.
  void encode(const wgpu::CommandEncoder& encoder, const wgpu::BindGroupLayout& layout, const wgpu::TextureView& from,
              const wgpu::TextureView& target, const Params& values, wgpu::Color clear) {
    const wgpu::RenderPassColorAttachment attachment{
        .view = target, .loadOp = wgpu::LoadOp::Clear, .storeOp = wgpu::StoreOp::Store, .clearValue = clear};
    const wgpu::RenderPassDescriptor rd{.label = label, .colorAttachmentCount = 1, .colorAttachments = &attachment};
    auto pass = encoder.BeginRenderPass(&rd);
    if (from) {
      if (!written || params != values) {
        g_rt.dawnQueue.WriteBuffer(uniform, 0, values.data(), sizeof values);
        params = values;
        written = true;
      }
      if (!group || source.Get() != from.Get()) {
        const std::array entries{wgpu::BindGroupEntry{.binding = 0, .textureView = from},
                                 wgpu::BindGroupEntry{.binding = 1, .buffer = uniform, .size = sizeof(Params)}};
        const wgpu::BindGroupDescriptor bg{.layout = layout, .entryCount = entries.size(), .entries = entries.data()};
        group = g_rt.dawn.CreateBindGroup(&bg);
        source = from;
      }
      pass.SetPipeline(pipeline);
      pass.SetBindGroup(0, group);
      pass.Draw(3);
    }
    pass.End();
  }
};

struct Pipelines {
  bool built = false, failed = false;
  wgpu::BindGroupLayout layout;
  Pass color, depth, velocity, sharpen;
  wgpu::Sampler sampler;
} g_pipes;

bool ensure_pipelines() {
  if (g_pipes.built || g_pipes.failed) return g_pipes.built;
  const std::array entries{
      wgpu::BindGroupLayoutEntry{.binding = 0, .visibility = wgpu::ShaderStage::Fragment,
                                 .texture = wgpu::TextureBindingLayout{.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                                                                       .viewDimension = wgpu::TextureViewDimension::e2D}},
      wgpu::BindGroupLayoutEntry{.binding = 1, .visibility = wgpu::ShaderStage::Fragment,
                                 .buffer = wgpu::BufferBindingLayout{.type = wgpu::BufferBindingType::Uniform}}};
  const wgpu::BindGroupLayoutDescriptor ld{.entryCount = entries.size(), .entries = entries.data()};
  g_pipes.layout = g_rt.dawn.CreateBindGroupLayout(&ld);
  const wgpu::SamplerDescriptor sd{.label = "FSR output sampler", .addressModeU = wgpu::AddressMode::ClampToEdge,
                                   .addressModeV = wgpu::AddressMode::ClampToEdge, .addressModeW = wgpu::AddressMode::ClampToEdge,
                                   .magFilter = wgpu::FilterMode::Linear, .minFilter = wgpu::FilterMode::Linear};
  g_pipes.sampler = g_rt.dawn.CreateSampler(&sd);
  using F = wgpu::TextureFormat;
  g_pipes.built = g_pipes.layout && g_pipes.sampler &&
                  g_pipes.color.init(g_pipes.layout, kColorShader, F::RGBA8Unorm, "FSR colour input") &&
                  g_pipes.depth.init(g_pipes.layout, kDepthShader, F::R32Float, "FSR depth input") &&
                  g_pipes.velocity.init(g_pipes.layout, kVelocityShader, F::RG16Float, "FSR motion input") &&
                  g_pipes.sharpen.init(g_pipes.layout, kSharpenShader, F::RGBA8Unorm, "FSR sharpening");
  g_pipes.failed = !g_pipes.built;
  if (g_pipes.failed) log(2, "FSR: Dawn pipeline creation failed");
  return g_pipes.built;
}

// ---- shared images ----------------------------------------------------------------------------------------------
struct SharedTex {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  wgpu::SharedTextureMemory shared;
  wgpu::Texture texture;
  wgpu::TextureView view;
  // Layouts of the last ownership transfer between the devices; the receiver repeats them.
  VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, newLayout = VK_IMAGE_LAYOUT_GENERAL;
  bool initialized = false;
  bool inAccess = false;
};

bool make_shared_tex(SharedTex& s, uint32_t width, uint32_t height, VkFormat vkFormat, VkImageUsageFlags vkUsage,
                     wgpu::TextureFormat format, wgpu::TextureUsage usage, const char* label) {
  VkExternalMemoryImageCreateInfo external{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  info.pNext = &external;
  if (vkFormat == VK_FORMAT_R8G8B8A8_UNORM) info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT; // Dawn: for sRGB views
  info.imageType = VK_IMAGE_TYPE_2D;
  info.format = vkFormat;
  info.extent = {width, height, 1};
  info.mipLevels = 1;
  info.arrayLayers = 1;
  info.samples = VK_SAMPLE_COUNT_1_BIT;
  info.tiling = VK_IMAGE_TILING_OPTIMAL;
  info.usage = vkUsage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (vk.CreateImage(g_rt.device, &info, nullptr, &s.image) != VK_SUCCESS) return false;
  VkMemoryRequirements need{};
  vk.GetImageMemoryRequirements(g_rt.device, s.image, &need);
  VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  dedicated.image = s.image;
  VkExportMemoryAllocateInfo exported{VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO};
  exported.pNext = &dedicated;
  exported.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  allocate.pNext = &exported;
  allocate.allocationSize = need.size;
  allocate.memoryTypeIndex = UINT32_MAX;
  for (uint32_t i = 0; i < g_rt.memory.memoryTypeCount && allocate.memoryTypeIndex == UINT32_MAX; ++i) {
    if ((need.memoryTypeBits >> i & 1) && (g_rt.memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
      allocate.memoryTypeIndex = i;
  }
  if (allocate.memoryTypeIndex == UINT32_MAX || vk.AllocateMemory(g_rt.device, &allocate, nullptr, &s.memory) != VK_SUCCESS ||
      vk.BindImageMemory(g_rt.device, s.image, s.memory, 0) != VK_SUCCESS)
    return false;
  VkMemoryGetFdInfoKHR get{VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR};
  get.memory = s.memory;
  get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
  int fd = -1;
  if (vk.GetMemoryFdKHR(g_rt.device, &get, &fd) != VK_SUCCESS) return false;
  wgpu::SharedTextureMemoryOpaqueFDDescriptor opaque{};
  opaque.vkImageCreateInfo = &info;
  opaque.memoryFD = fd;
  opaque.memoryTypeIndex = allocate.memoryTypeIndex;
  opaque.allocationSize = allocate.allocationSize;
  opaque.dedicatedAllocation = true;
  const wgpu::SharedTextureMemoryDescriptor md{.nextInChain = &opaque, .label = label};
  s.shared = g_rt.dawn.ImportSharedTextureMemory(&md);
  close(fd); // Dawn keeps a duplicate
  if (!s.shared || s.shared.IsDeviceLost()) return false;
  const wgpu::TextureDescriptor td{.label = label, .usage = usage, .size = {width, height, 1}, .format = format};
  s.texture = s.shared.CreateTexture(&td);
  if (!s.texture) return false;
  s.view = s.texture.CreateView();
  return true;
}

bool begin_access(SharedTex& s) {
  wgpu::SharedTextureMemoryVkImageLayoutBeginState layout{};
  layout.oldLayout = s.oldLayout;
  layout.newLayout = s.newLayout;
  wgpu::SharedTextureMemoryBeginAccessDescriptor b{};
  b.nextInChain = &layout;
  b.initialized = s.initialized;
  const uint64_t value = 1;
  if (g_rt.done) {
    b.fenceCount = 1;
    b.fences = &g_rt.done;
    b.signaledValueCount = 1;
    b.signaledValues = &value;
  }
  if (s.shared.BeginAccess(s.texture, &b) != wgpu::Status::Success) return false;
  s.inAccess = true;
  return true;
}

// Appends the sync files the upscaler has to wait for; the caller owns them.
void end_access(SharedTex& s, std::vector<int>& waits) {
  if (!s.inAccess) return;
  wgpu::SharedTextureMemoryVkImageLayoutEndState layout{};
  wgpu::SharedTextureMemoryEndAccessState state{};
  state.nextInChain = &layout;
  s.shared.EndAccess(s.texture, &state);
  s.inAccess = false;
  s.initialized = state.initialized;
  s.oldLayout = static_cast<VkImageLayout>(layout.oldLayout);
  s.newLayout = static_cast<VkImageLayout>(layout.newLayout);
  for (size_t i = 0; i < state.fenceCount; ++i) {
    wgpu::SharedFenceSyncFDExportInfo sync{};
    wgpu::SharedFenceExportInfo info{};
    info.nextInChain = &sync;
    state.fences[i].ExportInfo(&info);
    if (info.type != wgpu::SharedFenceType::SyncFD || sync.handle < 0) continue;
    if (const int fd = dup(sync.handle); fd >= 0) waits.push_back(fd);
  }
}

void close_all(std::vector<int>& files) {
  for (const int fd : files) close(fd);
  files.clear();
}

// ---- per-configuration instance ---------------------------------------------------------------------------------
struct ConfigKey {
  uint32_t rw = 0, rh = 0, ow = 0, oh = 0;
  const Module* module = nullptr;
  bool operator==(const ConfigKey&) const = default;
};

struct Instance {
  ConfigKey key;
  const Module* module = nullptr;
  SinUpscaler* upscaler = nullptr;
  SharedTex color, depth, motion, out;
  wgpu::Texture finalTexture;
  wgpu::TextureView finalView;
  MotionFlow flow;
  bool flowReady = false;
  bool needReset = true;
  bool hadSceneDepth = false;
  float previousJitter[2] = {0.f, 0.f};
  std::chrono::steady_clock::time_point lastFrame{};
  std::vector<int> waits; // what the next submission waits for
};
std::unique_ptr<Instance> g_instance;
bool g_failed = false; // the current configuration failed; retried when the configuration changes
ConfigKey g_failedKey;

void destroy_instance() {
  if (!g_instance) return;
  vk.DeviceWaitIdle(g_rt.device);
  for (auto& slot : g_rt.slots) slot.pending = slot.pending && vk.WaitForFences(g_rt.device, 1, &slot.fence, VK_TRUE, 0) != VK_SUCCESS;
  if (g_instance->upscaler) g_instance->module->destroy(g_instance->upscaler);
  for (SharedTex* s : {&g_instance->color, &g_instance->depth, &g_instance->motion, &g_instance->out}) {
    end_access(*s, g_instance->waits);
    // Dawn's import keeps the memory alive until its own work on it is done.
    if (s->image) vk.DestroyImage(g_rt.device, s->image, nullptr);
    if (s->memory) vk.FreeMemory(g_rt.device, s->memory, nullptr);
  }
  close_all(g_instance->waits);
  for (Pass* pass : {&g_pipes.color, &g_pipes.depth, &g_pipes.velocity, &g_pipes.sharpen}) {
    pass->group = {};
    pass->source = {};
  }
  g_instance.reset();
}

// Errors from importing the images must lead to FSR 1, not to the fatal uncaptured error callback.
struct ErrorScope {
  ErrorScope() { g_rt.dawn.PushErrorScope(wgpu::ErrorFilter::Validation); }
  bool failed() {
    bool error = true;
    const auto future = g_rt.dawn.PopErrorScope(
        wgpu::CallbackMode::WaitAnyOnly, [&error](wgpu::PopErrorScopeStatus, wgpu::ErrorType type, wgpu::StringView message) {
          error = type != wgpu::ErrorType::NoError;
          if (error) logf(2, "FSR: %.*s", static_cast<int>(message.length), message.data);
        });
    g_rt.dawn.GetAdapter().GetInstance().WaitAny(future, 1'000'000'000);
    return error;
  }
};

bool create_instance(const ConfigKey& key) {
  g_instance = std::make_unique<Instance>(); // destroy_instance() cleans up a partial one
  Instance& inst = *g_instance;
  inst.key = key;
  inst.module = key.module;
  using U = wgpu::TextureUsage;
  using F = wgpu::TextureFormat;
  constexpr auto target = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
  ErrorScope scope;
  const bool shared =
      make_shared_tex(inst.color, key.rw, key.rh, VK_FORMAT_R8G8B8A8_UNORM, target, F::RGBA8Unorm,
                      U::RenderAttachment | U::TextureBinding, "FSR colour") &&
      make_shared_tex(inst.depth, key.rw, key.rh, VK_FORMAT_R32_SFLOAT, target, F::R32Float, U::RenderAttachment, "FSR depth") &&
      make_shared_tex(inst.motion, key.rw, key.rh, VK_FORMAT_R16G16_SFLOAT, target, F::RG16Float, U::RenderAttachment,
                      "FSR motion") &&
      make_shared_tex(inst.out, key.ow, key.oh, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_STORAGE_BIT, F::RGBA8Unorm,
                      U::TextureBinding | U::CopySrc, "FSR output");
  if (scope.failed() || !shared) {
    log(2, "FSR: shared texture creation failed");
    return false;
  }
  const wgpu::TextureDescriptor sd{.label = "FSR final output",
                                   .usage = U::RenderAttachment | U::TextureBinding | U::CopySrc,
                                   .size = {key.ow, key.oh, 1},
                                   .format = F::RGBA8Unorm};
  inst.finalTexture = g_rt.dawn.CreateTexture(&sd);
  inst.finalView = inst.finalTexture.CreateView();
  SinUpscalerCreateInfo info{};
  info.instance = g_rt.instance;
  info.physicalDevice = g_rt.physicalDevice;
  info.device = g_rt.device;
  info.getInstanceProcAddr = g_rt.getInstanceProcAddr;
  info.shaderFloat16 = g_rt.shaderFloat16;
  info.renderWidth = key.rw;
  info.renderHeight = key.rh;
  info.outputWidth = key.ow;
  info.outputHeight = key.oh;
  info.log = [](int level, const char* message) { log(level, message); };
  inst.upscaler = inst.module->create(&info);
  if (!inst.upscaler) {
    logf(2, "%s could not start", inst.module->name.c_str());
    return false;
  }
  logf(0, "%s: %ux%u -> %ux%u", inst.module->name.c_str(), key.rw, key.rh, key.ow, key.oh);
  return true;
}

VkImageMemoryBarrier barrier(VkImage image, VkImageLayout from, VkImageLayout to, uint32_t fromFamily, uint32_t toFamily) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.srcAccessMask = fromFamily == VK_QUEUE_FAMILY_EXTERNAL ? 0 : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.dstAccessMask = toFamily == VK_QUEUE_FAMILY_EXTERNAL ? 0 : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = fromFamily;
  b.dstQueueFamilyIndex = toFamily;
  b.image = image;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  return b;
}

void read_timing(uint32_t slot) {
  uint64_t t[2]{};
  if (!g_rt.timestamps || vk.GetQueryPoolResults(g_rt.device, g_rt.timestamps, slot * 2, 2, sizeof t, t, sizeof t[0],
                                                VK_QUERY_RESULT_64_BIT) != VK_SUCCESS)
    return;
  g_rt.gpuMs += static_cast<double>(t[1] - t[0]) * g_rt.timestampPeriod * 1e-6;
  if (++g_rt.gpuSamples == 300) {
    logf(0, "FSR timing: %.2f ms GPU per frame", g_rt.gpuMs / g_rt.gpuSamples);
    g_rt.gpuMs = 0.0;
    g_rt.gpuSamples = 0;
  }
}

// Records and submits the upscaler on the second device, after Dawn's work and before Dawn's next use of the images.
bool run_upscaler(Instance& inst, bool reset) {
  const uint32_t index = g_rt.frameIndex++ % kSlots;
  Slot& slot = g_rt.slots[index];
  if (slot.pending) {
    if (vk.WaitForFences(g_rt.device, 1, &slot.fence, VK_TRUE, 2'000'000'000) != VK_SUCCESS) return false;
    vk.ResetFences(g_rt.device, 1, &slot.fence);
    slot.pending = false;
    read_timing(index);
  }
  vk.ResetCommandPool(g_rt.device, slot.pool, 0);
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  if (vk.BeginCommandBuffer(slot.commands, &begin) != VK_SUCCESS) return false;

  constexpr auto sampled = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
  constexpr auto external = VK_QUEUE_FAMILY_EXTERNAL;
  constexpr auto ignored = VK_QUEUE_FAMILY_IGNORED;
  const auto submitBarriers = [&](const std::vector<VkImageMemoryBarrier>& list) {
    if (!list.empty())
      vk.CmdPipelineBarrier(slot.commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0,
                            nullptr, 0, nullptr, static_cast<uint32_t>(list.size()), list.data());
  };
  std::vector<VkImageMemoryBarrier> acquire, transition;
  for (SharedTex* s : {&inst.color, &inst.depth, &inst.motion}) {
    acquire.push_back(barrier(s->image, s->oldLayout, s->newLayout, external, g_rt.queueFamily));
    if (s->newLayout != sampled) transition.push_back(barrier(s->image, s->newLayout, sampled, ignored, ignored));
  }
  // The old output is not needed, so no ownership transfer: the wait on Dawn's last read is enough.
  acquire.push_back(barrier(inst.out.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, ignored, ignored));
  submitBarriers(acquire);
  submitBarriers(transition);

  if (g_rt.timestamps) {
    vk.CmdResetQueryPool(slot.commands, g_rt.timestamps, index * 2, 2);
    vk.CmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g_rt.timestamps, index * 2);
  }
  SinUpscalerFrame frame{};
  frame.commandBuffer = slot.commands;
  frame.color = inst.color.image;
  frame.depth = inst.depth.image;
  frame.motion = inst.motion.image;
  frame.output = inst.out.image;
  current_jitter(frame.jitterX, frame.jitterY);
  const auto now = std::chrono::steady_clock::now();
  frame.reset = reset;
  frame.frameTimeMs = reset ? 16.67f : std::chrono::duration<float, std::milli>(now - inst.lastFrame).count();
  inst.lastFrame = now;
  if (!inst.module->dispatch(inst.upscaler, &frame)) {
    vk.EndCommandBuffer(slot.commands);
    return false;
  }
  if (g_rt.timestamps)
    vk.CmdWriteTimestamp(slot.commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, g_rt.timestamps, index * 2 + 1);

  std::vector<VkImageMemoryBarrier> release;
  for (SharedTex* s : {&inst.color, &inst.depth, &inst.motion, &inst.out}) {
    s->oldLayout = s == &inst.out ? VK_IMAGE_LAYOUT_GENERAL : sampled;
    s->newLayout = sampled;
    release.push_back(barrier(s->image, s->oldLayout, s->newLayout, g_rt.queueFamily, external));
  }
  submitBarriers(release);
  if (vk.EndCommandBuffer(slot.commands) != VK_SUCCESS) return false;

  while (slot.waits.size() < inst.waits.size()) {
    const VkSemaphoreCreateInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkSemaphore semaphore = VK_NULL_HANDLE;
    if (vk.CreateSemaphore(g_rt.device, &info, nullptr, &semaphore) != VK_SUCCESS) return false;
    slot.waits.push_back(semaphore);
  }
  const uint32_t waitCount = static_cast<uint32_t>(inst.waits.size());
  for (uint32_t i = 0; i < waitCount; ++i) {
    VkImportSemaphoreFdInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR};
    import.semaphore = slot.waits[i];
    import.flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT;
    import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
    import.fd = inst.waits[i];
    if (vk.ImportSemaphoreFdKHR(g_rt.device, &import) != VK_SUCCESS) return false;
    inst.waits[i] = -1; // the driver owns it now
  }
  inst.waits.clear();
  const std::vector<VkPipelineStageFlags> stages(waitCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT);
  VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submit.waitSemaphoreCount = waitCount;
  submit.pWaitSemaphores = slot.waits.data();
  submit.pWaitDstStageMask = stages.data();
  submit.commandBufferCount = 1;
  submit.pCommandBuffers = &slot.commands;
  submit.signalSemaphoreCount = 1;
  submit.pSignalSemaphores = &slot.done;
  if (vk.QueueSubmit(g_rt.queue, 1, &submit, slot.fence) != VK_SUCCESS) return false;
  slot.pending = true;

  VkSemaphoreGetFdInfoKHR get{VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR};
  get.semaphore = slot.done;
  get.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT;
  int fd = -1;
  if (vk.GetSemaphoreFdKHR(g_rt.device, &get, &fd) != VK_SUCCESS) return false;
  g_rt.done = {};
  if (fd >= 0) { // -1: already finished
    wgpu::SharedFenceSyncFDDescriptor sync{};
    sync.handle = fd;
    const wgpu::SharedFenceDescriptor fence{.nextInChain = &sync, .label = "FSR done"};
    g_rt.done = g_rt.dawn.ImportSharedFence(&fence);
    close(fd); // Dawn keeps a duplicate
    if (!g_rt.done) return false;
  }
  inst.out.initialized = true;
  return true;
}

bool fail(const ConfigKey& key, const char* why) {
  g_failed = true;
  g_failedKey = key;
  logf(2, "FSR %ux%u -> %ux%u failed: %s; using FSR 1 until the configuration changes", key.rw, key.rh, key.ow, key.oh, why);
  destroy_instance();
  return false;
}
} // namespace

// ---- public API -------------------------------------------------------------------------------------------------
void start(const wgpu::Device& device, const wgpu::AdapterInfo& adapterInfo, wgpu::BackendType backend,
           bool deviceHasSharing, const std::string&) {
  shutdown(); // start() restarts after a failed device initialisation
  if (backend != wgpu::BackendType::Vulkan) return;
  if (!deviceHasSharing) {
    log(1, "Temporal FSR is off: the graphics device cannot share textures");
    return;
  }
  g_rt.dawn = device;
  g_rt.dawnQueue = device.GetQueue();
  g_rt.initThread = std::thread([vendorId = adapterInfo.vendorID, deviceId = adapterInfo.deviceID] {
    const bool fsr3 = load(g_rt.fsr3, "libsin_fsr3.so");
    const bool fsr4 = load(g_rt.fsr4, "libsin_fsr4.so");
    if (!fsr3 && !fsr4) return;
    if (const char* why = create_device(vendorId, deviceId)) {
      logf(1, "Temporal FSR is off: %s", why);
      return;
    }
    if (fsr4) g_rt.fsr4Available.store(true);
    logf(0, "Temporal FSR available: %s %s", g_rt.fsr4.name.c_str(), g_rt.fsr3.name.c_str());
    g_rt.available.store(true, std::memory_order_release);
  });
}

bool fsr_ready() noexcept { return g_rt.available.load(std::memory_order_acquire); }
void set_fsr_version(int major) noexcept { g_rt.version.store(major); }
bool fsr4_available() noexcept { return fsr_ready() && g_rt.fsr4Available.load(); }

namespace {
const Module* choose_module() {
  const bool fsr4 = g_rt.fsr4Available.load() && (g_rt.version.load() != 3 || !g_rt.fsr3.handle);
  if (fsr4) return &g_rt.fsr4;
  return g_rt.fsr3.handle ? &g_rt.fsr3 : nullptr;
}
} // namespace

void shutdown() noexcept {
  if (g_rt.initThread.joinable()) g_rt.initThread.join();
  g_rt.available.store(false);
  g_rt.fsr4Available.store(false);
  destroy_instance();
  g_pipes = {};
  g_rt.done = {};
  destroy_device();
  unload(g_rt.fsr3);
  unload(g_rt.fsr4);
  g_failed = false;
  g_rt.dawn = {};
  g_rt.dawnQueue = {};
}

bool dispatch(wgpu::CommandEncoder& encoder, const DispatchParams& p, Output& output) {
  if (!p.fsr || !fsr_ready()) return false;
  ConfigKey key{p.renderWidth, p.renderHeight, p.outputWidth, p.outputHeight, choose_module()};
  if (!key.module) return false;
  if (g_failed && g_failedKey == key) return false;
  g_failed = false;
  if (key.rw == 0 || key.rh == 0 || key.ow < key.rw || key.oh < key.rh || !p.color || !ensure_pipelines()) return false;
  if (!g_instance || g_instance->key != key) {
    destroy_instance();
    bool created = create_instance(key);
    if (!created && key.module == &g_rt.fsr4) {
      // The GPU cannot run the network: FSR 3 for the rest of the session.
      g_rt.fsr4Available.store(false);
      destroy_instance();
      key.module = choose_module();
      created = key.module && create_instance(key);
    }
    if (!created) return fail(key, "could not create its resources");
  }
  Instance& inst = *g_instance;
  if (static_cast<bool>(p.depth) != inst.hadSceneDepth) inst.needReset = true;
  inst.hadSceneDepth = static_cast<bool>(p.depth);
  const bool reset = p.reset || inst.needReset;
  if (reset && inst.flowReady) inst.flow.invalidate_history();
  if (!begin_access(inst.color) || !begin_access(inst.depth) || !begin_access(inst.motion))
    return fail(key, "Dawn BeginAccess failed");

  // 1. Dawn: write colour, depth and motion into the shared images.
  g_pipes.color.encode(encoder, g_pipes.layout, p.color, inst.color.view, {}, {0, 0, 0, 1});
  g_pipes.depth.encode(encoder, g_pipes.layout, p.depth, inst.depth.view,
                       {p.depthRect[0], p.depthRect[1], p.depthRect[2], p.depthRect[3], p.reversedDepth ? 1.f : 0.f}, {0.5, 0, 0, 0});
  float jx = 0.f, jy = 0.f;
  current_jitter(jx, jy);
  if (g_constantMotion.load()) {
    g_pipes.velocity.encode(encoder, g_pipes.layout, {}, inst.motion.view, {}, {g_constantMotionX.load(), g_constantMotionY.load(), 0, 0});
  } else if (p.velocity) {
    g_pipes.velocity.encode(encoder, g_pipes.layout, reset ? wgpu::TextureView{} : p.velocity, inst.motion.view,
                            {p.velocityRect[0], p.velocityRect[1], p.velocityRect[2], p.velocityRect[3], p.previousNativeWeight}, {});
    if (inst.flowReady) inst.flow.invalidate_history();
  } else {
    // A display copy without a velocity buffer: estimate the motion from the images.
    if (!inst.flowReady && !(inst.flowReady = inst.flow.init(g_rt.dawn) && inst.flow.resize(key.rw, key.rh)))
      return fail(key, "optical flow initialization failed");
    inst.flow.encode(encoder, inst.color.view, inst.motion.view, reset, jx - inst.previousJitter[0], jy - inst.previousJitter[1]);
  }
  inst.previousJitter[0] = jx;
  inst.previousJitter[1] = jy;
  const wgpu::CommandBufferDescriptor cbd{.label = "FSR input command buffer"};
  const auto commands = encoder.Finish(&cbd);
  g_rt.dawnQueue.Submit(1, &commands);
  encoder = g_rt.dawn.CreateCommandEncoder();
  for (SharedTex* s : {&inst.color, &inst.depth, &inst.motion}) end_access(*s, inst.waits);

  // 2. The upscaler on the second device.
  if (!run_upscaler(inst, reset)) return fail(key, "the upscaler reported an error");
  inst.needReset = false;

  // 3. Dawn reads the result.
  if (!begin_access(inst.out)) return fail(key, "Dawn BeginAccess(output) failed");
  g_pipes.sharpen.encode(encoder, g_pipes.layout, inst.out.view, inst.finalView, {p.sharpness > 0.01f ? p.sharpness : 0.f}, {0, 0, 0, 1});
  output = {.texture = inst.finalTexture, .view = inst.finalView, .size = {key.ow, key.oh, 1},
            .format = wgpu::TextureFormat::RGBA8Unorm, .sampler = g_pipes.sampler};
  return true;
}

void after_submit() noexcept {
  if (g_instance) end_access(g_instance->out, g_instance->waits);
}

} // namespace aurora::webgpu::dlss
