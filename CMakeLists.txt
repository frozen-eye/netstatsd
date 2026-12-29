cmake_minimum_required(VERSION 3.16)
project(netstatsd VERSION 0.1.0 LANGUAGES C)

option(NETSTATSD_ASAN "Build with AddressSanitizer" OFF)
option(NETSTATSD_UBSAN "Build with UndefinedBehaviorSanitizer" OFF)
option(NETSTATSD_WERROR "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(GNUInstallDirs)
include(CTest)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)

add_library(netstatsd_options INTERFACE)
target_include_directories(netstatsd_options INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(netstatsd_options INTERFACE
  _GNU_SOURCE
  _FILE_OFFSET_BITS=64
  _TIME_BITS=64
  NETSTATSD_VERSION="${PROJECT_VERSION}")
target_compile_options(netstatsd_options INTERFACE
  -Wall -Wextra -Wpedantic -Wformat=2 $<$<BOOL:${NETSTATSD_WERROR}>:-Werror>)
foreach(san IN ITEMS ASAN:address UBSAN:undefined)
  string(REPLACE ":" ";" san ${san})
  list(GET san 0 name)
  list(GET san 1 flag)
  if(NETSTATSD_${name})
    target_compile_options(netstatsd_options INTERFACE
      -fsanitize=${flag} -fno-sanitize-recover=all -fno-omit-frame-pointer)
    target_link_options(netstatsd_options INTERFACE -fsanitize=${flag})
  endif()
endforeach()

add_library(netstatsd_core STATIC
  src/backends/ethtool_ioctl.c
  src/backends/rtnetlink.c
  src/core/benchmark.c
  src/core/collector.c
  src/core/config.c
  src/core/counters.c
  src/core/metrics.c
  src/core/profile.c
  src/core/scheduler.c
  src/core/schema.c
  src/output/file_rotation.c
  src/output/jsonl.c
  src/output/stdout.c
  src/profiles/mv88e6xxx.c
  src/profiles/ocelot.c
  src/profiles/sparx5.c
  src/profiles/standard.c
  src/util/logging.c
  src/util/time.c)
target_link_libraries(netstatsd_core PUBLIC netstatsd_options)

add_executable(netstatsd src/main.c)
target_link_libraries(netstatsd PRIVATE netstatsd_core)

install(TARGETS netstatsd RUNTIME DESTINATION ${CMAKE_INSTALL_SBINDIR})
# Installed as documentation only: activating the service or a configuration
# is left to the administrator.
install(FILES config/netstatsd.conf systemd/netstatsd.service
  DESTINATION ${CMAKE_INSTALL_DOCDIR}/examples)

if(BUILD_TESTING)
  add_subdirectory(tests)
endif()
