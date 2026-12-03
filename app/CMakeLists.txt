cmake_minimum_required(VERSION 3.5)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(savesyncad C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "Save SyncAD")
set(VITA_TITLEID  "SSAD00001")
set(VITA_VERSION  "00.65")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O2 -std=gnu11 -DSX_VITA=1")

# The libraries libcurl needs depend on how the SDK built it (OpenSSL in the tested image): ask curl-config.
set(CURL_LIBS_LINE "-lcurl -lssl -lcrypto -lz")
set(CURL_CONFIG "${VITASDK}/arm-vita-eabi/bin/curl-config")
if(EXISTS "${CURL_CONFIG}")
  execute_process(COMMAND sh "${CURL_CONFIG}" --static-libs
                  OUTPUT_VARIABLE _curl_out RESULT_VARIABLE _curl_rc OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
  if(_curl_rc EQUAL 0 AND NOT "${_curl_out}" STREQUAL "")
    set(CURL_LIBS_LINE "${_curl_out}")
  endif()
endif()
message(STATUS "curl libraries: ${CURL_LIBS_LINE}")
separate_arguments(CURL_LIBS UNIX_COMMAND "${CURL_LIBS_LINE}")
# curl-config may retain the SDK build machine's absolute archive path.
# Let the Vita linker find libcurl in its active sysroot, preserving link order.
list(FIND CURL_LIBS "/usr/local/vitasdk/arm-vita-eabi/lib/libcurl.a" _curl_archive_index)
if(NOT _curl_archive_index EQUAL -1)
  list(REMOVE_AT CURL_LIBS ${_curl_archive_index})
  list(INSERT CURL_LIBS ${_curl_archive_index} "-lcurl")
endif()

# libcurl (sched_yield) and OpenSSL (pthread_*) need the pthread library; it must come AFTER them on the link line.
file(GLOB _pthread_files "${VITASDK}/arm-vita-eabi/lib/libpthread*.a")
set(PTHREAD_LIBS "")
foreach(_f ${_pthread_files})
  get_filename_component(_n "${_f}" NAME_WE)
  string(REGEX REPLACE "^lib" "" _n "${_n}")
  list(APPEND PTHREAD_LIBS "${_n}")
endforeach()
if(NOT PTHREAD_LIBS)
  set(PTHREAD_LIBS pthread)
endif()

set(CORE ${CMAKE_SOURCE_DIR}/../src/core)
add_executable(${PROJECT_NAME}
  main.c net.c button_hints.c ../src/vita/adhoc_ptp.c ../src/vita/netstack.c ../src/vita/vcurl.c ${CORE}/session.c ${CORE}/dropbox.c ${CORE}/cloudrows.c ${CORE}/jsonlite.c
  ${CORE}/autosync.c ${CORE}/syncstate.c ${CORE}/syncbase.c
  ${CORE}/hbcatalog.c
  ${CORE}/library.c ${CORE}/sfo.c ${CORE}/kvstore.c ${CORE}/zip.c ${CORE}/backup.c
  ${CORE}/transfer.c ${CORE}/proto.c ${CORE}/sha256.c ${CORE}/crc32.c ${CORE}/transport.c
)

target_link_libraries(${PROJECT_NAME}
  vita2d
  ${CURL_LIBS}
  ${PTHREAD_LIBS}
  SceRegistryMgr_stub SceRtc_stub
  ScePspnetAdhoc_stub SceNet_stub SceNetCtl_stub SceAppUtil_stub
  SceSysmodule_stub SceCtrl_stub SceDisplay_stub SceGxm_stub SceAppMgr_stub
  SceCommonDialog_stub ScePgf_stub ScePvf_stub
  freetype png jpeg z m c
)

# UNSAFE: the app reads ux0:user/00/savedata and the system registry.
vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME} UNSAFE)
vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
  FILE ${CMAKE_SOURCE_DIR}/cacert_small.pem cacert_small.pem
  FILE ${CMAKE_SOURCE_DIR}/assets/icon0.png sce_sys/icon0.png
  FILE ${CMAKE_SOURCE_DIR}/homebrew-catalog.txt homebrew-catalog.txt
  FILE ${CMAKE_SOURCE_DIR}/../docs/VitaHomebrewDB-LICENSE.txt catalog-LICENSE.txt
)
