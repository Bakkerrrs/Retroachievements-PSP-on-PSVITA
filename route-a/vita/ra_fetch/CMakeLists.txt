# ra_fetch: downloads RetroAchievements sets, and nothing else.
#
# WHY IT IS A SEPARATE MODULE. What breaks SceNotificationUtil is receiving from
# the network, and a set is 21 KB even compressed -- far above the measured
# ceiling. Running the download in the Adrenaline process keeps the damage away
# from SceShell, where the notifications live.
#
# For that this module imports SceNet and does NOT import SceNotificationUtil, so
# it can run in a process where that sysmodule does not exist. ra_notify could
# not: it imports both.
#
# And ra_adren cannot do it itself, although that would be the natural thing: a
# taiHEN plugin cannot statically import a sysmodule that is not already in the
# process (the Spike A finding). Hence a loader and a downloader instead of one
# module.
#
# The sources are shared with ra_notify WITHOUT COPYING THEM: they are the same
# files and they have to stay the same.
cmake_minimum_required(VERSION 3.10)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()
project(ra_fetch)
include("${VITASDK}/share/vita.cmake" REQUIRED)
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -Wextra -O3 -std=gnu99")
enable_language(C ASM)

set(NOTIFY_SRC ${CMAKE_CURRENT_SOURCE_DIR}/../ra_notify/src)

include_directories(${NOTIFY_SRC})

add_executable(ra_fetch
  src/main.c
  ${NOTIFY_SRC}/net.c
  ${NOTIFY_SRC}/ra_api.c
  ${NOTIFY_SRC}/httpbody.c
  ${NOTIFY_SRC}/setjson.c
  ${NOTIFY_SRC}/inflate.c
  ${NOTIFY_SRC}/mspath.c
  ${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/rcheevos/src/rhash/md5.c
)
target_include_directories(ra_fetch PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/../../../third_party/rcheevos/src/rhash)

target_link_libraries(ra_fetch
  SceLibKernel_stub
  SceIofilemgr_stub
  SceKernelThreadMgr_stub
  SceNet_stub
  gcc            # __aeabi_uidivmod, which -nostdlib leaves out
)
set_target_properties(ra_fetch PROPERTIES LINK_FLAGS "-nostdlib")
vita_create_self(ra_fetch.suprx ra_fetch UNSAFE CONFIG exports.yml)
