cmake_minimum_required(VERSION 3.22.1)
project(gravityport C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ---- the real runtime + generated code: reuse the top-level port/CMakeLists.txt targets ----
# (rt_core, rt_gxm, rt_media, rt_input, grgen). Desktop host (SDL2/Windows) is not built here.
get_filename_component(GR_PORT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(GR_BUILD_DESKTOP OFF CACHE BOOL "" FORCE)
# Always an optimised build (the runtime incl. gxm/openh264/faad2 is CPU-bound; Gradle's "debug" variant would give -O0).
# -DGR_ANDROID_DEBUG=ON keeps CMAKE_BUILD_TYPE as given.
option(GR_ANDROID_DEBUG "Allow a non-Release native build" OFF)
if(NOT GR_ANDROID_DEBUG AND NOT CMAKE_BUILD_TYPE STREQUAL "Release")
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()
# every generated TU needs GBs of RAM: cap parallel gen compiles (override with -DGR_MAX_GEN_JOBS=N)
set(GR_MAX_GEN_JOBS 3 CACHE STRING "")
set(GR_GEN_OPT "-O2 -g0" CACHE STRING "")   # list syntax ("-O2;-g0") also works on the command line
separate_arguments(GR_GEN_OPT_LIST UNIX_COMMAND "${GR_GEN_OPT}")
set(GR_GEN_OPT "${GR_GEN_OPT_LIST}" CACHE STRING "" FORCE)
add_subdirectory("${GR_PORT_ROOT}" "${CMAKE_BINARY_DIR}/port")

# ---- Android shell: window/input/sensors/audio/log (platform.h implementation) ----
set(NATIVE_APP_GLUE_DIR "${ANDROID_NDK}/sources/android/native_app_glue")
add_library(native_app_glue STATIC "${NATIVE_APP_GLUE_DIR}/android_native_app_glue.c")
target_include_directories(native_app_glue PUBLIC "${NATIVE_APP_GLUE_DIR}")
target_compile_options(native_app_glue PRIVATE -Wno-unused-parameter)

add_library(gravityport SHARED
    main.cpp
    platform_android.cpp
    gr_log.c
    gr_crash.c
    gr_perfhint.cpp
)
target_include_directories(gravityport PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}"
    "${GR_PORT_ROOT}/runtime")
target_compile_options(gravityport PRIVATE -O2 -fno-strict-aliasing)
set_property(TARGET gravityport APPEND_STRING PROPERTY LINK_FLAGS " -u ANativeActivity_onCreate -Wl,--gc-sections")
# the same sources are built twice (30 fps gen/ and 60 fps gen60s2/); the 60 fps lib is shipped as libgravityport60.so
# (build_native.sh renames it when staging); nothing in the code depends on the file name.

# whole-archive so every subsystem export table and all generated functions are kept (same as desktop)
target_link_libraries(gravityport PRIVATE
    native_app_glue
    -Wl,--whole-archive rt_core rt_gxm rt_media rt_input -Wl,--no-whole-archive
    grgen
    android log aaudio dl m)

# ---- game importer (separate small lib for the launcher process) ----
add_subdirectory(import)
