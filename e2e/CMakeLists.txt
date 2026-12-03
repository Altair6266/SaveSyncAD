cmake_minimum_required(VERSION 3.5)

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  if(DEFINED ENV{VITASDK})
    set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
  else()
    message(FATAL_ERROR "Please define VITASDK to point to your SDK path!")
  endif()
endif()

project(savexfer_e2e C)
include("${VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "SaveXfer E2E")
set(VITA_TITLEID  "SXFR00001")
set(VITA_VERSION  "01.00")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wl,-q -Wall -O2 -std=gnu11 -DSX_VITA=1")

set(CORE ${CMAKE_SOURCE_DIR}/../src/core)
add_executable(${PROJECT_NAME}
  e2e_main.c
  ../src/vita/adhoc_ptp.c
  ${CORE}/crc32.c ${CORE}/proto.c ${CORE}/sha256.c ${CORE}/transfer.c ${CORE}/transport.c
  ${CORE}/session.c ${CORE}/syncstate.c
)

target_link_libraries(${PROJECT_NAME}
  vita2d
  ScePspnetAdhoc_stub SceNet_stub SceNetCtl_stub SceCommonDialog_stub
  SceSysmodule_stub SceCtrl_stub SceDisplay_stub SceGxm_stub SceAppMgr_stub SceAppUtil_stub
  ScePgf_stub ScePvf_stub
  freetype png jpeg z m c
)

vita_create_self(${PROJECT_NAME}.self ${PROJECT_NAME})
vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} ${PROJECT_NAME}.self
  VERSION ${VITA_VERSION}
  NAME ${VITA_APP_NAME}
)
