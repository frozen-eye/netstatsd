# AArch64 (Debian "arm64"). For another toolchain prefix or a
# sysroot, copy this file or pass -DCMAKE_C_COMPILER / -DCMAKE_SYSROOT.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER aarch64-linux-gnu-gcc)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
