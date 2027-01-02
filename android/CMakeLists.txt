# diatom for Android (plorp): libdiatom.so, loaded by the app's :game
# process. add_subdirectory() this and add the JNI file to it with
# target_sources(diatom PRIVATE ...); PD_INCLUDE is plorp's native/include.
# No SDL. The entry points are pd_diatom.h's.
cmake_minimum_required(VERSION 3.22)
project(diatom C)

get_filename_component(D "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
if(NOT PD_INCLUDE)
  set(PD_INCLUDE "${D}/../../native/include")
endif()

file(GLOB RC RELATIVE "${D}" "${D}/vendor/rcheevos/src/rcheevos/*.c")
list(TRANSFORM RC PREPEND "${D}/")
set(VENDOR ${RC}
  ${D}/vendor/rcheevos/src/rc_compat.c ${D}/vendor/rcheevos/src/rc_util.c
  ${D}/vendor/rcheevos/src/rc_version.c ${D}/vendor/rcheevos/src/rhash/md5.c
  ${D}/vendor/lz4/lz4.c ${D}/vendor/stb/stb_image_write.c)
set(OWN)
foreach(f main cheats pokes cheevos core env scale audio save proto options zip rewind hotkeys stylus dpadstick shot bezel)
  list(APPEND OWN ${D}/src/${f}.c)
endforeach()
list(APPEND OWN ${D}/port/android.c ${D}/port/android_audio.c ${D}/port/gkd_gl.c)

add_library(diatom_vendor STATIC ${VENDOR})
target_compile_options(diatom_vendor PRIVATE -std=gnu11 -O2 -fPIC -w)
target_compile_definitions(diatom_vendor PRIVATE RC_DISABLE_LUA)
target_include_directories(diatom_vendor PRIVATE ${D}/vendor/rcheevos/include
  ${D}/vendor/rcheevos/src ${D}/vendor/lz4 ${D}/vendor/stb)

add_library(diatom SHARED ${OWN})
target_include_directories(diatom PRIVATE ${D}/include ${D}/src ${D}/port ${PD_INCLUDE}
  ${D}/vendor/rcheevos/include ${D}/vendor/lz4 ${D}/vendor/stb)
target_compile_options(diatom PRIVATE -O2 -Wall -Wextra -Wno-unused-parameter
  $<$<COMPILE_LANGUAGE:C>:-std=gnu11>)
target_compile_definitions(diatom PRIVATE PLATFORM_ANDROID
  # In fast-forward only frames the panel can show are drawn (main.c DIATOM_FF_SHOW_US).
  DIATOM_PORT_FF_SKIP
  # A locked frame with no new picture waits for its refresh as one with does.
  DIATOM_PORT_DUPE_VSYNC
  # Vertical arcade games: turn the frame when the core asks.
  DIATOM_PORT_SOFTROTATE
  # The GKD's budgets.
  DIATOM_MAX_RESIDENT=40
  "DIATOM_REWIND_BUDGET_BYTES=(128u * 1024 * 1024)"
  DIATOM_REWIND_CAPTURE_EVERY=0 DIATOM_REWIND_MAX_DEPTH=1800)
set_source_files_properties(${D}/src/main.c PROPERTIES COMPILE_DEFINITIONS "main=diatom_main")
target_link_libraries(diatom PRIVATE diatom_vendor android nativewindow EGL GLESv3 aaudio log dl m)
target_link_options(diatom PRIVATE -Wl,-z,max-page-size=16384 -Wl,--no-undefined)

# diatom's port without the app, for /data/local/tmp: see pdtest.c.
option(DIATOM_PDTEST "build pdtest" OFF)
if(DIATOM_PDTEST)
  add_executable(pdtest ${D}/android/pdtest.c)
  target_include_directories(pdtest PRIVATE ${PD_INCLUDE})
  target_link_libraries(pdtest PRIVATE diatom)
endif()
