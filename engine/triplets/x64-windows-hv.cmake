# HashVault triplet: x64, dynamic CRT, DLL libraries (keeps LGPL components replaceable),
# release-only (engine is built as Release / RelWithDebInfo, both /MD),
# pinned to the Visual Studio 2022 toolset (v143) so every library and nvcc share one compiler.
set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE dynamic)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_PLATFORM_TOOLSET v143)
