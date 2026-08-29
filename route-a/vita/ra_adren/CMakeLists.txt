# ra_adren: the Adrenaline-side loader. It imports only preloaded libraries.
#
# THIS one goes in ux0:tai/config.txt, under *PSPEMUCFW. It is ra_spike_a2's twin
# in the other process: there it loads NOTIFICATION_UTIL and starts ra_notify,
# here it loads NET and starts ra_fetch.
#
# See the header comment in src/main.c for what it is for.
cmake_minimum_required(VERSION 3.10)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()
project(ra_adren)
include("${VITASDK}/share/vita.cmake" REQUIRED)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")
enable_language(C ASM)

include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../ra_notify/src)   # logmini.h

add_executable(ra_adren src/main.c)
target_link_libraries(ra_adren
  SceLibKernel_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceSysmodule_stub          # sceSysmoduleLoadModule; preloaded, always resolves
)
set_target_properties(ra_adren PROPERTIES LINK_FLAGS "-nostdlib")
vita_create_self(ra_adren.suprx ra_adren UNSAFE CONFIG exports.yml)
