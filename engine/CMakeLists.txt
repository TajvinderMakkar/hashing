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

# ---------------- common compile settings ----------------
add_library(hv_compile_options INTERFACE)
target_compile_options(hv_compile_options INTERFACE
  /W4 /permissive- /utf-8 /EHsc /Zc:__cplusplus /Zc:preprocessor /MP /guard:cf /sdl
  $<$<BOOL:${HASHVAULT_WARNINGS_AS_ERRORS}>:/WX>)
target_compile_definitions(hv_compile_options INTERFACE
  UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_options(hv_compile_options INTERFACE /guard:cf /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /CETCOMPAT)

configure_file(core/include/hashvault/version.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/hashvault/version.h @ONLY)

# ---------------- hashvault_core ----------------
add_library(hashvault_core STATIC
  core/src/algorithms.cpp
  core/src/error.cpp
  core/src/export.cpp
  core/src/file_hash.cpp
  core/src/file_reader.cpp
  core/src/hashers.cpp
  core/src/jobs.cpp
  core/src/json_views.cpp
  core/src/library.cpp
  core/src/log.cpp
  core/src/manifest.cpp
  core/src/multi_hasher.cpp
  core/src/probe.cpp
  core/src/rpc.cpp
  core/src/service.cpp
  core/src/sqlite.cpp
  core/src/store.cpp
  core/src/system_info.cpp
  core/src/text.cpp
  core/src/walker.cpp
)
target_include_directories(hashvault_core PUBLIC core/include ${CMAKE_CURRENT_BINARY_DIR}/generated)
target_link_libraries(hashvault_core
  PUBLIC  hv_compile_options nlohmann_json::nlohmann_json
  PRIVATE OpenSSL::Crypto BLAKE3::blake3 xxHash::xxhash zlib-ng::zlib Crc32c::crc32c TBB::tbb
          unofficial::sqlite3::sqlite3 spdlog::spdlog LibArchive::LibArchive
          secur32 shell32 ole32)
target_compile_definitions(hashvault_core PRIVATE HV_CRC32C_VERSION="${Crc32c_VERSION}")

# ---------------- hashvault_engine (the sidecar executable) ----------------
add_executable(hashvault_engine app/main.cpp app/hashvault_engine.manifest)
target_link_libraries(hashvault_engine PRIVATE hashvault_core CLI11::CLI11)
target_link_options(hashvault_engine PRIVATE /ENTRY:wmainCRTStartup)
set_target_properties(hashvault_engine PROPERTIES VS_DEBUGGER_COMMAND_ARGUMENTS "--rpc")

install(TARGETS hashvault_engine RUNTIME DESTINATION .)
install(FILES $<TARGET_RUNTIME_DLLS:hashvault_engine> DESTINATION .)

# ---------------- tests ----------------
if(HASHVAULT_BUILD_TESTS)
  enable_testing()
  find_package(GTest CONFIG REQUIRED)
  add_executable(hashvault_tests
    tests/unit/test_vectors.cpp
    tests/unit/test_multi_hasher.cpp
    tests/unit/test_files.cpp
    tests/unit/test_manifest.cpp
    tests/unit/test_walker.cpp
    tests/unit/test_store.cpp
    tests/unit/test_jobs.cpp
    tests/unit/test_library.cpp
    tests/unit/test_rpc.cpp
    tests/unit/test_util.cpp
  )
  target_include_directories(hashvault_tests PRIVATE tests/unit)
  target_link_libraries(hashvault_tests PRIVATE hashvault_core GTest::gtest GTest::gtest_main OpenSSL::Crypto)
  target_compile_definitions(hashvault_tests PRIVATE
    HV_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/data"
    HV_BLAKE3_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/tests/data/blake3_test_vectors.json")
  include(GoogleTest)
  gtest_discover_tests(hashvault_tests DISCOVERY_MODE PRE_TEST PROPERTIES TIMEOUT 600)
endif()
