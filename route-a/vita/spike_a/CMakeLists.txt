# Route A - Spike A
#
# Structure copied from Princess-of-Sleeping/SceShell-Notification-PoC, which is
# a build that is known to work, with the stub list adjusted to the functions
# this spike actually calls. Each stub was resolved against
# vita-headers/db/360/*.yml -- see ../../FINDINGS.md.

cmake_minimum_required(VERSION 3.10)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(ra_spike_a)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")

enable_language(C ASM)

add_executable(ra_spike_a
  src/main.c
)

target_link_libraries(ra_spike_a
  SceLibKernel_stub          # sceIoOpen, sceClibVsnprintf, sceClibMemset
  SceIofilemgr_stub          # sceIoWrite, sceIoClose (NOT in SceLibKernel)
  SceKernelThreadMgr_stub    # sceKernelCreateThread/StartThread/DelayThread/GetProcessId
  SceKernelModulemgr_stub
  SceSysmodule_stub          # sceSysmoduleLoadModule
  SceNotificationUtil_stub   # sceNotificationUtilSendNotification
)

set_target_properties(ra_spike_a
  PROPERTIES LINK_FLAGS "-nostdlib"
)

vita_create_self(ra_spike_a.suprx ra_spike_a
  UNSAFE
  CONFIG exports.yml
)
