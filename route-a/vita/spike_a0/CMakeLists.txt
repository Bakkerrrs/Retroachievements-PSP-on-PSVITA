# Route A - Spike A0: the control for "does the plugin load at all?"
#
# The stub list is deliberately minimal. Only libraries that are preloaded in
# every process appear here -- no SceSysmodule, no SceNotificationUtil. That is
# the whole point of this spike: if A0 loads and Spike A does not, the difference
# is the sysmodule import.

cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(ra_spike_a0)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")
enable_language(C ASM)

add_executable(ra_spike_a0 src/main.c)

target_link_libraries(ra_spike_a0
  SceLibKernel_stub        # sceClibVsnprintf, sceClibMemset, sceIoOpen
  SceIofilemgr_stub        # sceIoWrite, sceIoClose, sceIoMkdir
  SceKernelThreadMgr_stub  # sceKernelGetProcessId + thread calls
)

set_target_properties(ra_spike_a0 PROPERTIES LINK_FLAGS "-nostdlib")

vita_create_self(ra_spike_a0.suprx ra_spike_a0
  UNSAFE
  CONFIG exports.yml
)
