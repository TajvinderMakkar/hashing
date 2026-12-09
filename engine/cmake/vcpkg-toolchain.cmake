# Locates vcpkg: $VCPKG_ROOT if set, otherwise C:/vcpkg.
if(DEFINED ENV{VCPKG_ROOT} AND EXISTS "$ENV{VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
  set(_hv_vcpkg "$ENV{VCPKG_ROOT}")
elseif(EXISTS "C:/vcpkg/scripts/buildsystems/vcpkg.cmake")
  set(_hv_vcpkg "C:/vcpkg")
else()
  message(FATAL_ERROR "vcpkg not found. Install it (https://github.com/microsoft/vcpkg) and set VCPKG_ROOT.")
endif()
include("${_hv_vcpkg}/scripts/buildsystems/vcpkg.cmake")
