cmake_minimum_required(VERSION 3.28)

project(HashVaultEngine VERSION 0.1.0 LANGUAGES C CXX)

if(NOT MSVC)
  message(FATAL_ERROR "HashVault's engine is built with MSVC (Visual Studio 2022 Build Tools, v143). "
                      "Configure with one of the presets: cmake --preset cpu")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# vcpkg dependencies are release-only (dynamic CRT /MD): no Debug configuration.
set(CMAKE_CONFIGURATION_TYPES "Release;RelWithDebInfo" CACHE STRING "" FORCE)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

option(HASHVAULT_BUILD_TESTS "Build unit tests and benchmarks" ON)
option(HASHVAULT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" ON)
option(HASHVAULT_ENABLE_CUDA "Build the optional CUDA backend (hashvault_cuda.dll); needs the CUDA Toolkit" ON)

# ---------------- dependencies (vcpkg manifest) ----------------
find_package(OpenSSL REQUIRED)
find_package(blake3 CONFIG REQUIRED)
find_package(xxHash CONFIG REQUIRED)
find_package(zlib-ng CONFIG REQUIRED)
find_package(Crc32c CONFIG REQUIRED)
find_package(TBB CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(LibArchive REQUIRED)
find_package(JPEG REQUIRED)
find_package(PNG CONFIG REQUIRED)
find_package(WebP CONFIG REQUIRED)
find_package(TIFF REQUIRED)
find_package(GIF REQUIRED)
find_package(libheif CONFIG REQUIRED)
# FFmpeg: LGPL build (no gpl/nonfree features in vcpkg.json), shared DLLs. vcpkg's FindFFMPEG
# wrapper gives include dirs and import libraries, not imported targets.
find_package(FFMPEG REQUIRED)
if(NOT FFMPEG_LIBRARIES MATCHES "swscale")
  message(FATAL_ERROR "FFmpeg was built without libswscale (vcpkg.json feature 'swscale')")
endif()
file(GLOB HV_FFMPEG_DLLS
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/avcodec-*.dll"
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/avformat-*.dll"
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/avutil-*.dll"
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/swscale-*.dll"
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/libz.dll")  # zlib, imported by avcodec/avformat
list(LENGTH HV_FFMPEG_DLLS _hv_ffmpeg_dll_count)
if(NOT _hv_ffmpeg_dll_count EQUAL 5)
  message(FATAL_ERROR "Expected 5 FFmpeg runtime DLLs, found: ${HV_FFMPEG_DLLS}")
endif()

# ---------------- common compile settings ----------------
add_library(hv_compile_options INTERFACE)
target_compile_options(hv_compile_options INTERFACE
  /W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus /Zc:preprocessor /MP /guard:cf /sdl
  $<$<BOOL:${HASHVAULT_WARNINGS_AS_ERRORS}>:/WX>)
target_compile_definitions(hv_compile_options INTERFACE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_options(hv_compile_options INTERFACE /guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT)

configure_file(core/include/hashvault/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/hashvault/version.h @ONLY)

# ---------------- PDQ (vendored, BSD; Meta ThreatExchange) ----------------
add_library(hv_pdq STATIC
  third_party/pdq/pdq/cpp/common/pdqhashtypes.cpp
  third_party/pdq/pdq/cpp/downscaling/downscaling.cpp
  third_party/pdq/pdq/cpp/hashing/pdqhashing.cpp
  third_party/pdq/pdq/cpp/hashing/torben.cpp
)
target_include_directories(hv_pdq SYSTEM PUBLIC third_party/pdq)
target_compile_options(hv_pdq PRIVATE /W0 /utf-8 /EHsc /guard:cf)  # third-party code: not held to /W4 /WX

# ---------------- TLSH (vendored, Apache-2.0 or BSD-3-Clause; Trend Micro) ----------------
# Standard "T1" digest: 128 buckets, 1-byte checksum. Only core/src/fuzzy.cpp includes its
# headers, because tlsh_win_version.h defines lower-case macros (e.g. `buckets`).
add_library(hv_tlsh STATIC
  third_party/tlsh/src/tlsh.cpp
  third_party/tlsh/src/tlsh_impl.cpp
  third_party/tlsh/src/tlsh_util.cpp
)
target_include_directories(hv_tlsh SYSTEM PUBLIC third_party/tlsh/include)
target_compile_definitions(hv_tlsh PUBLIC WINDOWS BUCKETS_128 CHECKSUM_1B)
# tlsh_impl.h picks its Q-ratio bit-field order with `#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__`, GCC macros that
# MSVC lacks; both read as 0, so the big-endian order is chosen and every digest's third byte comes out swapped
# against the reference hashes. Name the real (little-endian) byte order. tlsh.h only forward-declares TlshImpl, so
# this stays private to the library.
target_compile_definitions(hv_tlsh PRIVATE __ORDER_LITTLE_ENDIAN__=1234 __ORDER_BIG_ENDIAN__=4321
                                           __BYTE_ORDER__=__ORDER_LITTLE_ENDIAN__)
target_compile_options(hv_tlsh PRIVATE /W0 /utf-8 /EHsc /guard:cf)  # third-party code: not held to /W4 /WX

# ---------------- hashvault_core ----------------
add_library(hashvault_core STATIC
  core/src/algorithms.cpp
  core/src/compute.cpp
  core/src/error.cpp
  core/src/export.cpp
  core/src/file_hash.cpp
  core/src/file_reader.cpp
  core/src/fuzzy.cpp
  core/src/hashers.cpp
  core/src/image.cpp
  core/src/image_analysis.cpp
  core/src/image_decode.cpp
  core/src/image_meta.cpp
  core/src/image_simd_avx2.cpp
  core/src/jobs.cpp
  core/src/json_views.cpp
  core/src/library.cpp
  core/src/log.cpp
  core/src/manifest.cpp
  core/src/multi_hasher.cpp
  core/src/probe.cpp
  core/src/rpc.cpp
  core/src/service.cpp
  core/src/similarity.cpp
  core/src/sqlite.cpp
  core/src/store.cpp
  core/src/system_info.cpp
  core/src/text.cpp
  core/src/video.cpp
  core/src/video_analysis.cpp
  core/src/video_compare.cpp
  core/src/walker.cpp
)
target_include_directories(hashvault_core SYSTEM PRIVATE ${FFMPEG_INCLUDE_DIRS})
# cuda/include holds only the plain-C ABI header: the core never sees CUDA headers or libraries.
target_include_directories(hashvault_core PUBLIC core/include cuda/include ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(hashvault_core
  PUBLIC  hv_compile_options nlohmann_json::nlohmann_json
  PRIVATE OpenSSL::Crypto BLAKE3::blake3 xxHash::xxhash zlib-ng::zlib Crc32c::crc32c TBB::tbb
          unofficial::sqlite3::sqlite3 spdlog::spdlog LibArchive::LibArchive
          JPEG::JPEG PNG::PNG WebP::webp WebP::webpdemux TIFF::TIFF GIF::GIF heif hv_pdq hv_tlsh
          ${FFMPEG_LIBRARIES}
          secur32 shell32 ole32 user32)
target_compile_definitions(hashvault_core PRIVATE HV_CRC32C_VERSION="${Crc32c_VERSION}"
  HV_CUDA_BUILT=$<BOOL:${HASHVAULT_ENABLE_CUDA}>)
# AVX2 kernels: compiled for AVX2, called only after a CPUID check (scalar fallback otherwise).
set_source_files_properties(core/src/image_simd_avx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")

# ---------------- hashvault_engine (the sidecar executable) ----------------
add_executable(hashvault_engine app/main.cpp app/hashvault_engine.manifest)
target_link_libraries(hashvault_engine PRIVATE hashvault_core CLI11::CLI11)
target_link_options(hashvault_engine PRIVATE /ENTRY:wmainCRTStartup)
set_target_properties(hashvault_engine PROPERTIES VS_DEBUGGER_COMMAND_ARGUMENTS "--rpc")

install(TARGETS hashvault_engine RUNTIME DESTINATION .)
install(FILES $<TARGET_RUNTIME_DLLS:hashvault_engine> DESTINATION .)

# libheif's AV1 (AVIF) decoder is a plugin DLL loaded at run time from the executable's folder;
# it and its dav1d dependency are not import-linked, so copy and install them explicitly.
set(HV_HEIF_PLUGIN_FILES
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/plugins/libheif/heif-dav1d.dll"
  "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/dav1d.dll"
  ${HV_FFMPEG_DLLS})
function(hv_copy_heif_plugins target)
  foreach(f IN LISTS HV_HEIF_PLUGIN_FILES)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${f}" "$<TARGET_FILE_DIR:${target}>")
  endforeach()
endfunction()
hv_copy_heif_plugins(hashvault_engine)
install(FILES ${HV_HEIF_PLUGIN_FILES} DESTINATION .)

# ---------------- hashvault_cuda (optional GPU backend, loaded at run time) ----------------
# The engine never links it: hashvault_core loads it with LoadLibraryExW (compute.cpp), so the
# engine runs on machines without an NVIDIA GPU or driver. It imports only cudart64_13.dll
# (redistributable), which loads the driver lazily.
if(HASHVAULT_ENABLE_CUDA)
  if(NOT DEFINED CMAKE_CUDA_ARCHITECTURES)
    set(CMAKE_CUDA_ARCHITECTURES all)  # SASS for every supported GPU + PTX for the newest
  endif()
  set(CMAKE_CUDA_RUNTIME_LIBRARY Shared)
  enable_language(CUDA)
  find_package(CUDAToolkit REQUIRED)
  if(CUDAToolkit_VERSION_MAJOR LESS 13)
    message(FATAL_ERROR "HashVault's GPU backend needs CUDA Toolkit 13.x (found ${CUDAToolkit_VERSION})")
  endif()
  execute_process(COMMAND "${CMAKE_CUDA_COMPILER}" --list-gpu-code OUTPUT_VARIABLE _hv_gpu_codes OUTPUT_STRIP_TRAILING_WHITESPACE)
  string(REPLACE "\n" " " _hv_gpu_codes "${_hv_gpu_codes}")
  message(STATUS "HashVault CUDA ${CUDAToolkit_VERSION}, GPU code: ${_hv_gpu_codes}")

  add_library(hashvault_cuda SHARED cuda/src/hv_cuda.cu)
  target_include_directories(hashvault_cuda PRIVATE core/include cuda/include)
  target_link_libraries(hashvault_cuda PRIVATE CUDA::cudart)
  target_compile_definitions(hashvault_cuda PRIVATE HV_CUDA_ARCH_LIST="${_hv_gpu_codes}" NOMINMAX WIN32_LEAN_AND_MEAN)
  target_compile_options(hashvault_cuda PRIVATE
    $<$<COMPILE_LANGUAGE:CUDA>:--Werror=all-warnings -Xcompiler=/W4,/WX,/utf-8,/guard:cf $<$<CONFIG:RelWithDebInfo>:-lineinfo>>)
  target_link_options(hashvault_cuda PRIVATE /guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT)
  # CUDA 13.2+ on Windows: "shared" links the hybrid runtime (cudart.lib), which is built into
  # the DLL and reaches the driver at run time; nothing imports cudart64_13.dll, so it is not
  # shipped. check_imports.cmake verifies the DLL imports no NVIDIA DLL.
  set_target_properties(hashvault_cuda PROPERTIES CUDA_STANDARD 20 CUDA_STANDARD_REQUIRED ON
    CUDA_RUNTIME_LIBRARY Shared)
  function(hv_copy_cuda target)
    add_dependencies(${target} hashvault_cuda)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:hashvault_cuda>" "$<TARGET_FILE_DIR:${target}>")
  endfunction()
  hv_copy_cuda(hashvault_engine)
  install(TARGETS hashvault_cuda RUNTIME DESTINATION .)
else()
  function(hv_copy_cuda target)
  endfunction()
endif()

# ---------------- tests ----------------
if(HASHVAULT_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  add_executable(hashvault_tests
    tests/unit/test_vectors.cpp
    tests/unit/test_multi_hasher.cpp
    tests/unit/test_files.cpp
    tests/unit/test_image.cpp
    tests/unit/test_image_jobs.cpp
    tests/unit/test_similarity.cpp
    tests/unit/test_video.cpp
    tests/unit/test_video_jobs.cpp
    tests/unit/image_test_util.cpp
    tests/unit/test_manifest.cpp
    tests/unit/test_walker.cpp
    tests/unit/test_store.cpp
    tests/unit/test_jobs.cpp
    tests/unit/test_library.cpp
    tests/unit/test_rpc.cpp
    tests/unit/test_util.cpp
    tests/unit/test_compute.cpp
    tests/unit/test_fuzzy.cpp
  )
  target_include_directories(hashvault_tests PRIVATE tests/unit)
  target_link_libraries(hashvault_tests PRIVATE hashvault_core GTest::gtest GTest::gtest_main OpenSSL::Crypto JPEG::JPEG)
  target_compile_definitions(hashvault_tests PRIVATE
    HV_CUDA_BUILT=$<BOOL:${HASHVAULT_ENABLE_CUDA}>
    HV_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    HV_BLAKE3_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/blake3_test_vectors.json")
  hv_copy_heif_plugins(hashvault_tests)
  hv_copy_cuda(hashvault_tests)

  # The engine must not import any CUDA DLL (ARCHITECTURE.md §8.2).
  get_filename_component(_hv_linker_dir "${CMAKE_LINKER}" DIRECTORY)
  find_program(HV_DUMPBIN dumpbin HINTS "${_hv_linker_dir}" REQUIRED)
  add_test(NAME EngineImportsNoCuda
    COMMAND ${CMAKE_COMMAND} -DDUMPBIN=${HV_DUMPBIN} -DEXE=$<TARGET_FILE:hashvault_engine>
            -DCUDA_DLL=$<$<BOOL:${HASHVAULT_ENABLE_CUDA}>:$<TARGET_FILE:hashvault_cuda>>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_imports.cmake)

  find_package(benchmark CONFIG REQUIRED)
  add_executable(hashvault_bench tests/bench/bench_hash.cpp tests/bench/bench_image.cpp tests/bench/bench_video.cpp tests/unit/image_test_util.cpp)
  target_include_directories(hashvault_bench PRIVATE tests/unit)
  target_link_libraries(hashvault_bench PRIVATE hashvault_core benchmark::benchmark benchmark::benchmark_main JPEG::JPEG)
  target_compile_definitions(hashvault_bench PRIVATE HV_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data")
  hv_copy_heif_plugins(hashvault_bench)
  hv_copy_cuda(hashvault_bench)

  include(GoogleTest)
  gtest_discover_tests(hashvault_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 600)
endif()
