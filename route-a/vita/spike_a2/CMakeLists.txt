# ra_spike_a2: the SceShell-side loader. It imports only preloaded libraries.
#
# THIS one goes in ux0:tai/config.txt, under *main. It loads the sysmodules and
# then starts ra_notify, which is the module that cannot be loaded by taiHEN.
# See the header comment in src/main.c.
cmake_minimum_required(VERSION 3.10)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()
project(ra_spike_a2)
include("${VITASDK}/share/vita.cmake" REQUIRED)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")
enable_language(C ASM)

# logmini.h is taken from ra_notify, NOT copied.
#
# There was a byte-identical copy in src/, and it fell behind the moment the
# original changed: the logs moved to <ms>/RA/logs/ and this module kept writing
# to ux0:data. Two copies of a shared file is exactly the kind of thing that
# drifts apart without anyone noticing, the same call already made for
# mspath.h.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/../ra_notify/src)

add_executable(ra_spike_a2 src/main.c)
target_link_libraries(ra_spike_a2
  SceLibKernel_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceSysmodule_stub          # sceSysmoduleLoadModule; preloaded, always resolves
)
set_target_properties(ra_spike_a2 PROPERTIES LINK_FLAGS "-nostdlib")
vita_create_self(ra_spike_a2.suprx ra_spike_a2 UNSAFE CONFIG exports.yml)
