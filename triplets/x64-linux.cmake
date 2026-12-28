set(VCPKG_TARGET_ARCHITECTURE x64)
set(VCPKG_CRT_LINKAGE dynamic)
set(VCPKG_LIBRARY_LINKAGE static)

set(VCPKG_CMAKE_SYSTEM_NAME Linux)


# DirectXMath's sal.h otherwise defines __null away, which breaks GCC's NULL and omp.h
set(VCPKG_CXX_FLAGS "-DPAL_STDCPP_COMPAT")
set(VCPKG_C_FLAGS "-DPAL_STDCPP_COMPAT")
