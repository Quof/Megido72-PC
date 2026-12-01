cmake_minimum_required(VERSION 3.24)
project(m72host VERSION 0.4.3 LANGUAGES C CXX)

# m72host — native Windows/Linux runtime for Megido 72 (offline build 2.0.1).
# Runs the game's original ARM64 libgk.so under dynarmic (ARM64 -> x86-64 JIT) and implements every
# Android/OS service it needs on the host ("HLE"). See ../PLAN.md.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)   # no C++20 modules here; avoids synthetic std-module targets
if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "" FORCE)
endif()

# ---- dynarmic (pinned clone in third_party/dynarmic; A64 frontend only) -------------------------
set(DYNARMIC_FRONTENDS "A64" CACHE STRING "" FORCE)
set(DYNARMIC_TESTS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_WARNINGS_AS_ERRORS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_USE_BUNDLED_EXTERNALS ON CACHE BOOL "" FORCE)
set(DYNARMIC_USE_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(DYNARMIC_ENABLE_CPU_FEATURE_DETECTION ON CACHE BOOL "" FORCE)
# Boost is header-only for dynarmic (icl, variant). Point BOOST_ROOT at an extracted release.
if (NOT BOOST_ROOT AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../tools/boost/boost-1.92.0")
    set(BOOST_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../tools/boost/boost-1.92.0")
endif()
set(Boost_NO_SYSTEM_PATHS ON)
add_subdirectory(third_party/dynarmic EXCLUDE_FROM_ALL)
# dynarmic/fmt/mcl rely on standard headers that older libc++/libstdc++ included transitively; current
# toolchains don't. Force-include a compat header into those targets instead of patching their sources.
foreach(t dynarmic mcl fmt)
    if (TARGET ${t} AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_include_directories(${t} BEFORE PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/cmake/compat")
        target_compile_options(${t} PRIVATE -include m72_compat_std.h)
    endif()
endforeach()

# ---- SDL3 (vendored release 3.4.20, static): window, GLES context, input, controllers ----------
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
add_subdirectory(third_party/SDL EXCLUDE_FROM_ALL)

option(M72_DYNARMIC_ONLY "Only configure dynarmic (toolchain smoke test)" OFF)
if (M72_DYNARMIC_ONLY)
    return()
endif()

# ---- the runtime ---------------------------------------------------------------------------------
add_executable(m72host
    src/main.cpp
    src/core/log.cpp
    src/core/perf.cpp
    src/core/profiler.cpp
    src/core/guest_memory.cpp
    src/core/elf_loader.cpp
    src/core/cpu.cpp
    src/core/hle.cpp
    src/core/runtime.cpp
    src/hle/libc_memory_string.cpp
    src/hle/libc_misc.cpp
    src/hle/pthread.cpp
    src/hle/jni.cpp
    src/hle/syscall.cpp
    src/hle/vfs.cpp
    src/hle/prefetch.cpp
    src/hle/libc_stdio.cpp
    src/hle/libc_extra.cpp
    src/hle/apk.cpp
    src/hle/android_ndk.cpp
    src/hle/egl_gles.cpp
    src/hle/opensl.cpp
    src/hle/java_android.cpp
    src/app/android_app.cpp
    src/app/game_patches.cpp
    src/app/native_lz.cpp
    src/app/frame_rate.cpp
    src/app/text_cap.cpp
    src/ui/edit_box.cpp
    src/ui/toast.cpp
    src/ui/settings_menu.cpp
    src/app/settings.cpp
    src/app/game_bridge.cpp
    src/app/game_files.cpp
    src/app/save_slots.cpp
    src/ui/launcher.cpp
    src/media/movie.cpp
    src/platform/window_sdl.cpp
    third_party/miniz/miniz.c
)
# Movies: FFmpeg (LGPL, shared libraries). Windows: the build in ../tools/ffmpeg (DLLs are copied next
# to the executable); Linux: the system's libav* via pkg-config. Without FFmpeg, movies are skipped.
option(M72_WITH_FFMPEG "Movie playback with FFmpeg" ON)
if(M72_WITH_FFMPEG)
    if(WIN32)
        if(NOT EXISTS "${M72_FFMPEG_DIR}/include/libavformat/avformat.h")
            file(GLOB _m72_ff_dirs LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/../tools/ffmpeg/ffmpeg-*-win64-lgpl-shared*")
            foreach(_d ${_m72_ff_dirs})
                if(IS_DIRECTORY "${_d}" AND EXISTS "${_d}/include/libavformat/avformat.h")
                    set(M72_FFMPEG_DIR "${_d}" CACHE PATH "FFmpeg shared build (include/, lib/, bin/)" FORCE)
                endif()
            endforeach()
        endif()
        if(EXISTS "${M72_FFMPEG_DIR}/include/libavformat/avformat.h")
            target_include_directories(m72host PRIVATE "${M72_FFMPEG_DIR}/include")
            foreach(_l avformat avcodec avutil swscale swresample)
                target_link_libraries(m72host PRIVATE "${M72_FFMPEG_DIR}/lib/lib${_l}.dll.a")
                file(GLOB _dll "${M72_FFMPEG_DIR}/bin/${_l}-*.dll")
                list(APPEND _m72_ff_dlls ${_dll})
            endforeach()
            target_compile_definitions(m72host PRIVATE M72_HAVE_FFMPEG=1)
            add_custom_command(TARGET m72host POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_m72_ff_dlls} "$<TARGET_FILE_DIR:m72host>")
            message(STATUS "m72host: movies via FFmpeg in ${M72_FFMPEG_DIR}")
        else()
            message(WARNING "m72host: FFmpeg not found (set M72_FFMPEG_DIR); movies will be skipped")
        endif()
    else()
        # Linux: a shared FFmpeg build that travels with the program (the release package: BtbN's LGPL
        # build in ../tools/ffmpeg; its libraries are copied to lib/ next to the executable and found
        # through RPATH $ORIGIN/lib, so the package works whatever FFmpeg version a distro has), else
        # the system's libav* via pkg-config.
        if(NOT EXISTS "${M72_FFMPEG_DIR}/include/libavformat/avformat.h")
            file(GLOB _m72_ff_dirs LIST_DIRECTORIES true "${CMAKE_CURRENT_SOURCE_DIR}/../tools/ffmpeg/ffmpeg-*-linux64-lgpl-shared*")
            foreach(_d ${_m72_ff_dirs})
                if(IS_DIRECTORY "${_d}" AND EXISTS "${_d}/include/libavformat/avformat.h")
                    set(M72_FFMPEG_DIR "${_d}" CACHE PATH "FFmpeg shared build (include/, lib/)" FORCE)
                endif()
            endforeach()
        endif()
        if(EXISTS "${M72_FFMPEG_DIR}/include/libavformat/avformat.h")
            target_include_directories(m72host PRIVATE "${M72_FFMPEG_DIR}/include")
            foreach(_l avformat avcodec avutil swscale swresample)
                target_link_libraries(m72host PRIVATE "${M72_FFMPEG_DIR}/lib/lib${_l}.so")
                # the file named by the library's SONAME (libavformat.so.62), as a real file
                file(GLOB _sos "${M72_FFMPEG_DIR}/lib/lib${_l}.so.*")
                foreach(_so ${_sos})
                    if(_so MATCHES "/lib${_l}\\.so\\.[0-9]+$")
                        list(APPEND _m72_ff_sos "${_so}")
                    endif()
                endforeach()
            endforeach()
            target_compile_definitions(m72host PRIVATE M72_HAVE_FFMPEG=1)
            # DT_RPATH (not RUNPATH): also used for the FFmpeg libraries' own dependencies on each other
            # (only that: no build-machine paths in the executable)
            set_target_properties(m72host PROPERTIES INSTALL_RPATH "\$ORIGIN/lib" BUILD_WITH_INSTALL_RPATH ON)
            target_link_options(m72host PRIVATE "-Wl,--disable-new-dtags")
            add_custom_command(TARGET m72host POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:m72host>/lib"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_m72_ff_sos} "$<TARGET_FILE_DIR:m72host>/lib")
            message(STATUS "m72host: movies via FFmpeg in ${M72_FFMPEG_DIR}")
        else()
            find_package(PkgConfig)
            if(PKG_CONFIG_FOUND)
                pkg_check_modules(M72_FFMPEG IMPORTED_TARGET libavformat libavcodec libavutil libswscale libswresample)
            endif()
            if(M72_FFMPEG_FOUND)
                target_link_libraries(m72host PRIVATE PkgConfig::M72_FFMPEG)
                target_compile_definitions(m72host PRIVATE M72_HAVE_FFMPEG=1)
                message(STATUS "m72host: movies via the system's FFmpeg")
            else()
                message(WARNING "m72host: FFmpeg not found (set M72_FFMPEG_DIR, or install the FFmpeg development packages); movies will be skipped")
            endif()
        endif()
    endif()
endif()

# Window background artwork (original placeholder, tools/scripts/make_background.py), the window
# icon and the UI font (M PLUS 1p subset, SIL OFL; tools/scripts/make_ui_font.py), next to the exe.
add_custom_command(TARGET m72host POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:m72host>/assets"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/assets/background.jpg"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.png" "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui_font.ttf"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets/ui_font_OFL.txt" "$<TARGET_FILE_DIR:m72host>/assets")

# Game patches (Python, run inside the game's own interpreter) are built into the executable.
set(M72_PATCHES "${CMAKE_CURRENT_SOURCE_DIR}/patches/m72_patches.py")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${M72_PATCHES}")
file(READ "${M72_PATCHES}" M72_PATCHES_SRC)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/gen/m72_patches.inc.tmp" "R\"M72PY(${M72_PATCHES_SRC})M72PY\"\n")
configure_file("${CMAKE_CURRENT_BINARY_DIR}/gen/m72_patches.inc.tmp" "${CMAKE_CURRENT_BINARY_DIR}/gen/m72_patches.inc" COPYONLY)
target_include_directories(m72host PRIVATE src third_party/miniz third_party/stb "${CMAKE_CURRENT_BINARY_DIR}/gen")
target_link_libraries(m72host PRIVATE SDL3::SDL3-static)
target_compile_definitions(m72host PRIVATE M72_VERSION="${PROJECT_VERSION}")
set_source_files_properties(third_party/miniz/miniz.c PROPERTIES COMPILE_OPTIONS "-w")
target_link_libraries(m72host PRIVATE dynarmic)

if (WIN32)
    target_sources(m72host PRIVATE src/platform/win32/platform_win32.cpp)
    # Application icon (Explorer, taskbar, Alt+Tab) + version info, from assets/icon.ico
    # (tools/scripts/make_icon.py builds it from assets/icon.png).
    enable_language(RC)
    set(M72_ICON_ICO "${CMAKE_CURRENT_SOURCE_DIR}/assets/icon.ico")
    set(M72_MANIFEST "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/win32/m72host.manifest")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${M72_ICON_ICO}" "${M72_MANIFEST}")
    configure_file(src/platform/win32/m72host.rc.in "${CMAKE_CURRENT_BINARY_DIR}/gen/m72host.rc" @ONLY)
    target_sources(m72host PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/gen/m72host.rc")
    target_compile_definitions(m72host PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE)
    # A windowed program: no console window when started from Explorer (output goes to the terminal
    # it was started from, see platform::attach_parent_console, and always to m72host.log).
    set_target_properties(m72host PROPERTIES WIN32_EXECUTABLE ON)
    target_link_libraries(m72host PRIVATE winmm)   # timeBeginPeriod (the debugging profiler)
    target_link_libraries(m72host PRIVATE ole32 shell32 uuid)   # IFileOperation (move to the Recycle Bin)
    if (MINGW)
        target_link_options(m72host PRIVATE -static)   # self-contained .exe (no MinGW runtime DLLs)
    endif()
else()
    target_sources(m72host PRIVATE src/platform/posix/platform_posix.cpp)
    find_package(Threads REQUIRED)
    target_link_libraries(m72host PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
    # A portable binary: the C++ runtime inside the executable, so it only needs the system's glibc
    # (the one it was built against or newer). SDL loads X11/Wayland/GL/audio libraries at run time.
    option(M72_STATIC_CXX_RUNTIME "Link libstdc++ and libgcc statically" ON)
    if (M72_STATIC_CXX_RUNTIME AND CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
        target_link_options(m72host PRIVATE -static-libstdc++ -static-libgcc)
    endif()
endif()

if (CMAKE_CXX_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(m72host PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
