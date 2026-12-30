# Shared by the product build and the dependency-free platform test configuration.
get_filename_component(MKW_HOST_RUNTIME_DIR "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# POSIX guest-fiber scheduling (runtime/src/host_context.cpp) needs a symmetric
# stackful-coroutine primitive to stand in for Win32 Fibers. libco's co_switch() transfers
# directly to any other created coroutine, matching SwitchToFiber's semantics exactly (unlike
# asymmetric resume/yield coroutine libraries, which would need every call site restructured).
# Vendored from upstream (higan-emu/libco @ e18e09d, 2019-10-16, ISC license; valgrind.h is
# separately BSD-style licensed, see third_party/libco/LICENSE). Windows keeps native Fibers;
# Apple Silicon uses the project's x18-safe AArch64 assembly backend, while Intel macOS uses
# libco's existing System V AMD64 backend.
if(MKW_PLATFORM_LINUX OR MKW_PLATFORM_MACOS_X86_64)
    add_library(mkw_libco STATIC "${MKW_HOST_RUNTIME_DIR}/third_party/libco/libco.c")
    add_library(mkw::libco ALIAS mkw_libco)
    target_include_directories(mkw_libco PUBLIC "${MKW_HOST_RUNTIME_DIR}/third_party/libco")
    set_target_properties(mkw_libco PROPERTIES UNITY_BUILD OFF)
endif()

# Disc importer (runtime/src/disc_import.cpp): container codecs plus libcrypto for the Wii partition's AES and SHA-1.
# Windows links static codecs from SIN_CODEC_PREFIX and uses the system's CNG instead.
if(MKW_PLATFORM_LINUX)
    find_package(ZLIB REQUIRED)
    find_package(BZip2 REQUIRED)
    find_package(LibLZMA REQUIRED)
    find_package(OpenSSL REQUIRED COMPONENTS Crypto)
    find_library(SIN_ZSTD_LIBRARY zstd REQUIRED)
    set(SIN_DISC_LIBRARIES ZLIB::ZLIB BZip2::BZip2 LibLZMA::LibLZMA OpenSSL::Crypto "${SIN_ZSTD_LIBRARY}")

    # The translator needs an extracted disc before the game itself can be built, so the importer is also a tool.
    add_executable(sin_disc_extract EXCLUDE_FROM_ALL
        "${MKW_HOST_RUNTIME_DIR}/tools/disc_extract.cpp" "${MKW_HOST_RUNTIME_DIR}/src/disc_import.cpp")
    target_include_directories(sin_disc_extract PRIVATE "${MKW_HOST_RUNTIME_DIR}/include" "${MKW_HOST_RUNTIME_DIR}/src")
    target_compile_features(sin_disc_extract PRIVATE cxx_std_20)
    set_target_properties(sin_disc_extract PROPERTIES UNITY_BUILD OFF)
    target_link_libraries(sin_disc_extract PRIVATE ${SIN_DISC_LIBRARIES} ${CMAKE_DL_LIBS})
endif()

# This deliberately small library contains host services that are safe to
# validate before guest memory and fiber work makes a full runtime build viable.
add_library(mkw_platform STATIC "${MKW_HOST_RUNTIME_DIR}/src/platform/host_platform.cpp")
target_include_directories(mkw_platform PUBLIC "${MKW_HOST_RUNTIME_DIR}/include")
target_compile_features(mkw_platform PUBLIC cxx_std_17)
set_target_properties(mkw_platform PROPERTIES UNITY_BUILD OFF)

if(MKW_PLATFORM_WINDOWS)
    target_compile_definitions(mkw_platform PRIVATE NOMINMAX)
    target_link_libraries(mkw_platform PUBLIC shell32 ole32 uuid)
endif()
