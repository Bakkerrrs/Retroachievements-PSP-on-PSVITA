# ra_notify: the module that imports SceNotificationUtil.
#
# taiHEN does NOT load it. ra_spike_a2 loads it at runtime, after calling
# sceSysmoduleLoadModule(SCE_SYSMODULE_NOTIFICATION_UTIL), which is what makes
# these imports resolvable. See the header comment in src/main.c.
cmake_minimum_required(VERSION 3.10)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()
project(ra_notify)
include("${VITASDK}/share/vita.cmake" REQUIRED)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")
enable_language(C ASM)
include_directories(../../../third_party/rcheevos/src/rhash)
# The "no networking" arm of the banner A/B: cmake -DRA_NO_NET=ON
#
# Not calling the network is not enough: it must not be LINKED. If the module
# imported SceNet, it would only load if somebody had loaded the sysmodule first,
# and then the control would not be a control. With this the configuration is
# exactly what it was when the banners did show over the game.
option(RA_NO_NET "Build with no networking at all (the banner A/B's control)" OFF)
if(RA_NO_NET)
  add_definitions(-DRA_NO_NET)
  set(RA_NET_SRCS "")
  set(RA_NET_STUB "")
else()
  set(RA_NET_SRCS src/ra_api.c src/httpbody.c src/setjson.c src/inflate.c ../../../third_party/rcheevos/src/rhash/md5.c)
  set(RA_NET_STUB SceNet_stub)
endif()

add_executable(ra_notify
  src/main.c
  src/net.c          # with RA_NO_NET it reduces to memcpy/memset
  ${RA_NET_SRCS}     # ra_api.c and the vendored md5, untouched
)

target_link_libraries(ra_notify
  SceLibKernel_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceNotificationUtil_stub    # resolvable only if the sysmodule is already loaded
  ${RA_NET_STUB}              # likewise: SCE_SYSMODULE_NET, loaded by
                              # ra_spike_a2. Empty with -DRA_NO_NET: with no
                              # SceNet import the module loads without anyone
                              # loading the sysmodule, which is exactly the A/B's
                              # control arm.
  SceSysmodule_stub           # only the probe uses it (sceSysmoduleIsLoaded and
                              # reloading NOTIFICATION_UTIL). SceShell has it.
  gcc                         # see below
)
# -lgcc: the module links with -nostdlib, which drops libgcc as well as libc. On
# ARM the software integer division lives there (__aeabi_uidivmod). The link
# failed with "undefined reference to __aeabi_uidivmod" when the login was added,
# because turning the token into text divides by 10. It is not a platform
# limitation: it is exactly the same oversight already resolved on the PSP side
# in src/Makefile, where -lgcc supplies the soft-float and __udivdi3.
set_target_properties(ra_notify PROPERTIES LINK_FLAGS "-nostdlib")
vita_create_self(ra_notify.suprx ra_notify UNSAFE CONFIG exports.yml)
