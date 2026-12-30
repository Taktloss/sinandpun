# libsin_fsr3.so: AMD FSR 3.1 for the native Vulkan build (docs/LINUX.md). The sources come from
# tools/fetch_fsr_linux.sh. A shared library of its own, because AMD's backend wraps Vulkan functions at link time.
set(FFX_SDK "${SIN_FSR3_DIR}/FidelityFX-SDK/sdk" CACHE PATH "FidelityFX SDK v1.1.4 sdk directory" FORCE)
add_subdirectory("${SIN_FSR3_DIR}/fsr3-linux" fsr3-linux EXCLUDE_FROM_ALL)

add_library(sin_fsr3 SHARED fsr3_module.cpp)
target_compile_features(sin_fsr3 PRIVATE cxx_std_20)
target_compile_options(sin_fsr3 PRIVATE -include "${SIN_FSR3_DIR}/fsr3-linux/ffx_linux_compat.h")
target_link_libraries(sin_fsr3 PRIVATE ffx_fsr3upscaler_vk)
set_target_properties(sin_fsr3 PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_link_options(sin_fsr3 PRIVATE "LINKER:--exclude-libs,ALL" "LINKER:-Bsymbolic" "LINKER:--no-undefined")
