# SE64 Android M3 shell: libmain.so (SDL_main stub + present paths).
#
# Inputs (all optional at this layer, passed by build-native.sh / gradle):
#   SE64_SDL2_SOURCE      - SDL2 source tree -> built from source (preferred for the APK)
#   SE64_SDL2_INCLUDE_DIR / SE64_SDL2_LIBRARY - prebuilt SDL2 (verified recovery-image path)
#   SE64_DXVK_DIR         - private donor DXVK offscreen build (lib + include/);
#                           enables -DSE64_ANDROID_DXVK headless present path
cmake_minimum_required(VERSION 3.22.1)
project(se64main LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
# The verified driver tree builds with FP contraction off; keep the shell identical.
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-ffp-contract=off>)

find_library(log-lib log)
find_library(android-lib android)

if(SE64_SDL2_SOURCE)
    set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)
    add_subdirectory(${SE64_SDL2_SOURCE} sdl2-binary EXCLUDE_FROM_ALL)
    set(SDL2_TARGET SDL2::SDL2)
    message(STATUS "se64: building SDL2 from source: ${SE64_SDL2_SOURCE}")
else()
    if(NOT SE64_SDL2_INCLUDE_DIR OR NOT SE64_SDL2_LIBRARY)
        message(FATAL_ERROR "se64: provide SE64_SDL2_SOURCE or SE64_SDL2_INCLUDE_DIR+SE64_SDL2_LIBRARY")
    endif()
    add_library(se64_sdl2_prebuilt SHARED IMPORTED)
    set_target_properties(se64_sdl2_prebuilt PROPERTIES IMPORTED_LOCATION "${SE64_SDL2_LIBRARY}")
    add_library(se64_sdl2_if INTERFACE)
    target_include_directories(se64_sdl2_if INTERFACE "${SE64_SDL2_INCLUDE_DIR}")
    target_link_libraries(se64_sdl2_if INTERFACE se64_sdl2_prebuilt)
    set(SDL2_TARGET se64_sdl2_if)
    message(STATUS "se64: prebuilt SDL2: ${SE64_SDL2_LIBRARY}")
endif()

add_library(main SHARED se64_main.c se64_diagnostics.c se64_present_sw.c se64_present_row.c)
target_include_directories(main PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
target_link_options(main PRIVATE "-Wl,-z,max-page-size=16384" "-Wl,--allow-multiple-definition")
find_library(z-lib z)
target_link_libraries(main ${SDL2_TARGET} ${log-lib} ${android-lib} ${z-lib})

# Optional Gradle/CMake driver path; the reproducible APK task uses
# build-driver-libmain.sh to compile the same SE64_ANDROID_DRIVER entry point.
set(SE64_DRIVER_SOURCE "" CACHE FILEPATH "Generated SE64 driver C source")
set(SE64_DRIVER_INCLUDE_DIRS "" CACHE STRING "Generated driver include directories")
set(SE64_DRIVER_OBJECTS "" CACHE STRING "ARM64 driver object files")
set(SE64_DRIVER_LIBS "" CACHE STRING "ARM64 driver provider libraries")
if(SE64_DRIVER_SOURCE OR SE64_DRIVER_OBJECTS)
    if(NOT SE64_DRIVER_SOURCE OR NOT EXISTS "${SE64_DRIVER_SOURCE}")
        message(FATAL_ERROR "SE64_DRIVER_SOURCE must name the generated driver C source")
    endif()
    file(READ "${SE64_DRIVER_SOURCE}" se64_driver_text)
    if(NOT se64_driver_text MATCHES "SE64_ANDROID_SAVE_PROFILE64_H")
        message(FATAL_ERROR "Apply android_save_recipe64.py to an owned driver copy before configuring Android; unpatched drivers lose save persistence")
    endif()
    set_source_files_properties("${SE64_DRIVER_SOURCE}" PROPERTIES
        COMPILE_DEFINITIONS "main=se64_driver_main")
    target_sources(main PRIVATE "${SE64_DRIVER_SOURCE}" ${SE64_DRIVER_OBJECTS})
    if(SE64_DRIVER_INCLUDE_DIRS)
        target_include_directories(main PRIVATE ${SE64_DRIVER_INCLUDE_DIRS})
    endif()
    target_compile_definitions(main PRIVATE SE64_ANDROID_DRIVER=1)
    target_link_libraries(main ${SE64_DRIVER_LIBS} ${CMAKE_DL_LIBS})
endif()

option(SE64_ANDROID_EXEC_DRIVER "Launch the verified ARM64 headless ELF from nativeLibraryDir" OFF)
if(SE64_ANDROID_EXEC_DRIVER)
    target_compile_definitions(main PRIVATE SE64_ANDROID_EXEC_DRIVER=1)
endif()

# SE64 Android CPU performance helper (topology/affinity/ADPF/thermal/THP).
# See android/ANDROID-PERF.md for the integration guide. Off by default:
# the shell stays byte-identical unless the helper is requested.
option(SE64_ANDROID_PERF "Add android_perf64.c (affinity/ADPF/thermal/THP helper)" OFF)
if(SE64_ANDROID_PERF)
    if(NOT SE64_ANDROID_PERF_HELPER_DIR)
        # cpp -> main -> src -> app -> android -> tools/se64 root = five levels up
        set(SE64_ANDROID_PERF_HELPER_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../..")
    endif()
    if(NOT EXISTS "${SE64_ANDROID_PERF_HELPER_DIR}/android_perf64.c")
        message(FATAL_ERROR "se64: SE64_ANDROID_PERF_HELPER_DIR has no android_perf64.c")
    endif()
    target_sources(main PRIVATE "${SE64_ANDROID_PERF_HELPER_DIR}/android_perf64.c")
    target_include_directories(main PRIVATE "${SE64_ANDROID_PERF_HELPER_DIR}")
    message(STATUS "se64: android perf helper ON: ${SE64_ANDROID_PERF_HELPER_DIR}/android_perf64.c")
endif()

option(SE64_ANDROID_DXVK "Enable the headless DXVK readback present path (private donor libs)" OFF)
if(SE64_ANDROID_DXVK)
    if(NOT SE64_DXVK_DIR)
        message(FATAL_ERROR "se64: SE64_ANDROID_DXVK=ON requires SE64_DXVK_DIR")
    endif()
    if(EXISTS "${SE64_DXVK_DIR}/source")
        set(se64_dxvk_source "${SE64_DXVK_DIR}/source")
    else()
        set(se64_dxvk_source "${SE64_DXVK_DIR}")
    endif()
    target_sources(main PRIVATE se64_present_dxvk.cpp)
    target_compile_definitions(main PRIVATE SE64_ANDROID_DXVK)
    target_include_directories(main PRIVATE
        "${se64_dxvk_source}/android/app/jni/dxvk/include/native"
        "${se64_dxvk_source}/android/app/jni/dxvk/include/native/windows"
        "${se64_dxvk_source}/android/app/jni/dxvk/include/native/directx")
    # find_library is avoided: the NDK toolchain restricts search to the
    # sysroot (CMAKE_FIND_ROOT_PATH_MODE_LIBRARY=ONLY), so resolve the
    # documented private layout directly.
    set(se64_d3d11_lib "")
    set(se64_dxgi_lib "")
    foreach(base "${SE64_DXVK_DIR}/arm-offscreen" "${SE64_DXVK_DIR}")
        if(NOT se64_d3d11_lib AND EXISTS "${base}/libse64_d3d11.so")
            set(se64_d3d11_lib "${base}/libse64_d3d11.so")
        endif()
        if(NOT se64_dxgi_lib AND EXISTS "${base}/libse64_dxgi.so")
            set(se64_dxgi_lib "${base}/libse64_dxgi.so")
        endif()
    endforeach()
    if(NOT se64_d3d11_lib OR NOT se64_dxgi_lib)
        message(FATAL_ERROR "se64: DXVK libs not found under ${SE64_DXVK_DIR}")
    endif()
    target_link_libraries(main ${se64_d3d11_lib} ${se64_dxgi_lib})
    message(STATUS "se64: headless DXVK present path ON: ${se64_d3d11_lib}")
endif()
