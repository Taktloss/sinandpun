# The temporal upscalers for the native Vulkan build (docs/LINUX.md), each a shared library of its own.
function(sin_upscaler_library target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_VISIBILITY_PRESET hidden)
    target_link_options(${target} PRIVATE "LINKER:--exclude-libs,ALL" "LINKER:-Bsymbolic" "LINKER:--no-undefined")
endfunction()

if(EXISTS "${SIN_FSR3_DIR}/ready")
    # libsin_fsr3.so: AMD FSR 3.1 (tools/fetch_fsr_linux.sh). AMD's backend wraps Vulkan functions at link time.
    set(FFX_SDK "${SIN_FSR3_DIR}/FidelityFX-SDK/sdk" CACHE PATH "FidelityFX SDK v1.1.4 sdk directory" FORCE)
    add_subdirectory("${SIN_FSR3_DIR}/fsr3-linux" fsr3-linux EXCLUDE_FROM_ALL)
    add_library(sin_fsr3 SHARED fsr3_module.cpp)
    target_compile_options(sin_fsr3 PRIVATE -include "${SIN_FSR3_DIR}/fsr3-linux/ffx_linux_compat.h")
    target_link_libraries(sin_fsr3 PRIVATE ffx_fsr3upscaler_vk)
    sin_upscaler_library(sin_fsr3)
endif()

if(EXISTS "${SIN_FSR4_DIR}/ready")
    # libsin_fsr4.so: AMD FSR 4 (tools/fetch_fsr4_linux.sh). fsr4up-vk takes the shaders and the network from AMD's DLL.
    enable_language(ASM)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(fsr4 "${SIN_FSR4_DIR}/fsr4up-vk")
    set(fsr4_dll "${SIN_FSR4_DIR}/dll/amd_fidelityfx_upscaler_vk.dll")
    set(fsr4_gen "${CMAKE_CURRENT_BINARY_DIR}/fsr4")
    add_custom_command(OUTPUT "${fsr4_gen}/assets.bin" "${fsr4_gen}/assets_gen.h"
        COMMAND Python3::Interpreter -I "${fsr4}/tools/setup.py" --dll "${fsr4_dll}" --out "${fsr4_gen}"
        DEPENDS "${fsr4_dll}" "${fsr4}/tools/setup.py" "${fsr4}/data/model.json"
        COMMENT "Extracting the FSR 4 shaders from AMD's DLL" VERBATIM)
    add_library(sin_fsr4 SHARED fsr4_module.cpp "${fsr4}/src/fsr4up.cpp" "${fsr4}/src/assets.S"
        "${fsr4_gen}/assets.bin" "${fsr4_gen}/assets_gen.h")
    target_include_directories(sin_fsr4 SYSTEM PRIVATE "${fsr4}/third_party/amd-fidelityfx-api" "${fsr4_gen}")
    # As in fsr4up-vk: its constants match AMD's only without fused multiply-adds.
    target_compile_options(sin_fsr4 PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-ffp-contract=off>
        $<$<COMPILE_LANGUAGE:ASM>:-Wa,-I${fsr4_gen}>)
    set_source_files_properties("${fsr4}/src/assets.S" PROPERTIES OBJECT_DEPENDS "${fsr4_gen}/assets.bin")
    target_link_libraries(sin_fsr4 PRIVATE ${CMAKE_DL_LIBS})
    sin_upscaler_library(sin_fsr4)
endif()
