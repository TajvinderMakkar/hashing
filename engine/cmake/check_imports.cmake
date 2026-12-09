# Fails when hashvault_engine.exe imports a CUDA or NVIDIA DLL, or when hashvault_cuda.dll
# imports the driver (nvcuda.dll) directly instead of through the CUDA runtime.
# Usage: cmake -DDUMPBIN=... -DEXE=... [-DCUDA_DLL=...] -P check_imports.cmake
function(hv_imports file out)
  execute_process(COMMAND "${DUMPBIN}" /nologo /dependents "${file}" OUTPUT_VARIABLE txt RESULT_VARIABLE rc)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "dumpbin failed on ${file}")
  endif()
  string(REGEX MATCHALL "[A-Za-z0-9_.-]+\\.[dD][lL][lL]" dlls "${txt}")
  string(TOLOWER "${dlls}" dlls)
  set(${out} "${dlls}" PARENT_SCOPE)
endfunction()

hv_imports("${EXE}" engine_dlls)
foreach(d IN LISTS engine_dlls)
  if(d MATCHES "cuda|cudart|nvcuda|nvcuvid|nvml|hashvault_cuda")
    message(FATAL_ERROR "hashvault_engine.exe imports ${d}; the GPU backend must only be loaded at run time.")
  endif()
endforeach()
list(LENGTH engine_dlls n)
message(STATUS "hashvault_engine.exe imports ${n} DLLs, none of them CUDA")

if(CUDA_DLL)
  hv_imports("${CUDA_DLL}" cuda_dlls)
  # The hybrid CUDA runtime (CUDA 13.2+) loads the driver at run time, so the DLL itself loads
  # on machines without an NVIDIA driver. Any NVIDIA import would break that.
  foreach(d IN LISTS cuda_dlls)
    if(d MATCHES "nvcuda|nvcuvid|nvml|cudart|nvcudart")
      message(FATAL_ERROR "hashvault_cuda.dll imports ${d}; it must load on machines without an NVIDIA driver.")
    endif()
  endforeach()
  message(STATUS "hashvault_cuda.dll imports: ${cuda_dlls}")
endif()
