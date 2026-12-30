# CMake toolchain file for Xbox 360 RGH using open-source xenosworks/xsdk (GCC PowerPC).
# Usage (inside WSL2 / Linux where xsdk and xsdk-gcc are installed):
#   cmake -B build-x360 -G Ninja \
#     -DCMAKE_TOOLCHAIN_FILE=cmake/xbox360_xsdk.cmake \
#     -DTARGET_XBOX360=ON \
#     -DXSDK_ROOT=$HOME/xsdk \
#     -DXSDK_GCC=$HOME/xsdk-gcc
#   cmake --build build-x360
#   python3 $HOME/xsdk/tools/elf2xex.py build-x360/tenchu360 tenchu360.xex

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR powerpc64)

if(DEFINED ENV{XSDK_GCC})
    set(XSDK_GCC "$ENV{XSDK_GCC}")
elseif(NOT DEFINED XSDK_GCC)
    set(XSDK_GCC "$ENV{HOME}/xsdk-gcc")
endif()

set(CMAKE_C_COMPILER   "${XSDK_GCC}/bin/powerpc64-xbox360-elf-gcc")
set(CMAKE_CXX_COMPILER "${XSDK_GCC}/bin/powerpc64-xbox360-elf-g++")
set(CMAKE_AR           "${XSDK_GCC}/bin/powerpc64-xbox360-elf-ar")
set(CMAKE_RANLIB       "${XSDK_GCC}/bin/powerpc64-xbox360-elf-ranlib")

set(CMAKE_C_FLAGS_INIT   "-mcpu=cell -m32 -mbig-endian -O2")
set(CMAKE_CXX_FLAGS_INIT "-mcpu=cell -m32 -mbig-endian -O2 -fno-exceptions -fno-rtti")

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
