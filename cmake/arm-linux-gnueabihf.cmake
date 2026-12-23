# ARMv7-A hard float (Debian "armhf"). For another toolchain prefix or a
# sysroot, copy this file or pass -DCMAKE_C_COMPILER / -DCMAKE_SYSROOT.
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armv7l)
set(CMAKE_C_COMPILER arm-linux-gnueabihf-gcc)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
