cmake_minimum_required(VERSION 3.16)
# The native renderer test: the world the game had loaded round Riften, through our own sceGxm calls (no vitaGL), walkable.
# Data: the game's autotest "drawlist" (area_<n>.bin and the programs) -> tools/gxmtest_prep.py ->
# ux0:data/opensky_gxmtest/riften.gxt, beside the game's *.gxp. Results: ux0:data/opensky_gxmtest/log.txt

if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "toolchain file")
endif()

project(gxmtest C)
include("$ENV{VITASDK}/share/vita.cmake" REQUIRED)

set(VITA_APP_NAME "OpenSKY GXM test")
set(VITA_TITLEID  "OSKY00002")
set(VITA_VERSION  "01.00")

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wall -O2 -mfpu=neon -mcpu=cortex-a9")

add_executable(${PROJECT_NAME} main.c)
target_link_libraries(${PROJECT_NAME}
  SceGxm_stub SceDisplay_stub SceCtrl_stub ScePower_stub
  SceSysmodule_stub SceKernelDmacMgr_stub SceAppMgr_stub m c)

vita_create_self(eboot.bin ${PROJECT_NAME} UNSAFE)
vita_create_vpk(${PROJECT_NAME}.vpk ${VITA_TITLEID} eboot.bin VERSION ${VITA_VERSION} NAME ${VITA_APP_NAME})
