# =============================================================================
# PREAMBLE: Project Setup & Platform Validation
# =============================================================================
# - Enforce MinGW for Windows builds to prevent MSVC compatibility issues
# - Prevent in-source builds to maintain clean build directory separation
# - Initialize project with C/C++ support and enable IDE integration
# =============================================================================

cmake_minimum_required(VERSION 3.16)

if(APPLE)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/AppleResourceGen.cmake")
endif()
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FfmpegKitSources.cmake")
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FfmpegKitDependencies.cmake")

# set(CMAKE_MESSAGE_LOG_LEVEL DEBUG)

# Enforce MinGW when building for Windows
if(WIN32 AND NOT MINGW)
    message(FATAL_ERROR "Windows builds require MinGW. Use MinGW-w64 toolchain for cross-compilation. MSVC is currently not supported.")
endif()

if("${CMAKE_SOURCE_DIR}" STREQUAL "${CMAKE_BINARY_DIR}")
    message(FATAL_ERROR "In-source builds are not allowed.")
endif()

# Initialize Project
project(ffmpeg-kit VERSION 9.1 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJC)
endif()

# Export compile_commands.json for Clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS_DEBUG ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS_RELEASE ON)

option(BUILD_TESTS "Build tests" OFF)
option(FFMPEGKIT_VERIFY_FULL_GPL_ACCEPTANCE "Require the full GPL non-small acceptance profile" OFF)
option(FFMPEGKIT_WASM_HTTP_TEST_HOOKS
    "Build test-only HTTP AVIO heap lifecycle hooks into the Wasm module" OFF)
set(FFMPEGKIT_EXPORT_BASELINE "" CACHE FILEPATH "Approved same-target export baseline JSON")
option(ENABLE_LIBPLACEBO "Enable libplacebo" OFF)
option(ENABLE_LIBTENSORFLOW "Enable libtensorflow" OFF)
option(ENABLE_OPENVINO "Enable openvino" OFF)
option(ENABLE_LIBTORCH "Enable libtorch" OFF)
set(FFMPEG_KIT_WASM_PTHREAD_POOL_SIZE "4" CACHE STRING
    "Number of Emscripten pthread workers created when the WASM module starts")
set(FFMPEG_KIT_WASM_INITIAL_MEMORY "67108864" CACHE STRING
    "Initial memory size in bytes for the final Emscripten module")
# Emscripten's 64 KiB default pthread stack has no guard page, so FFmpeg's
# MPEG-TS input open overflowed it and silently corrupted adjacent heap memory.
set(FFMPEG_KIT_WASM_PTHREAD_STACK_SIZE "1048576" CACHE STRING
    "Default stack size in bytes for Emscripten pthreads")
set(FFMPEG_KIT_WASM_ENVIRONMENT "web,worker" CACHE STRING
    "Emscripten runtime environments for the generated Wasm module")

if(EMSCRIPTEN AND NOT FFMPEGKIT_EXPORT_BASELINE AND
   EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/docs/wasm-streaming-baseline-exports.json")
    set(FFMPEGKIT_EXPORT_BASELINE
        "${CMAKE_CURRENT_SOURCE_DIR}/docs/wasm-streaming-baseline-exports.json"
        CACHE FILEPATH "Approved same-target export baseline JSON" FORCE)
endif()

set(FFMPEGKIT_EXPORT_BASELINE_LOADER "" CACHE FILEPATH
    "WASM loader paired with the approved same-target export baseline")

set(_FFMPEGKIT_VERIFY_BINARY_EXPORTS_DEFAULT OFF)
if(EMSCRIPTEN AND FFMPEGKIT_EXPORT_BASELINE AND
   EXISTS "${FFMPEGKIT_EXPORT_BASELINE}")
    set(_FFMPEGKIT_VERIFY_BINARY_EXPORTS_DEFAULT ON)
endif()
option(FFMPEGKIT_VERIFY_BINARY_EXPORTS
    "Verify final FFmpegKit dynamic exports after linking"
    ${_FFMPEGKIT_VERIFY_BINARY_EXPORTS_DEFAULT})

# CMAKE_BUILD_TYPE is a CMake built-in string variable, not a boolean option.
# Using option() on it silently converts it to OFF. Use set() instead.
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type (Debug, Release, RelWithDebInfo, MinSizeRel)" FORCE)
endif()

# =============================================================================
# 1. OPTIONS & CONFIGURATION: Build Parameters & Path Validation
# =============================================================================
# - Configure build type (shared/static library, optional dependencies)
# - Validate FFmpeg source and build directory paths
# - Set build metadata (date, bundle type, version)
# ==============================================================================
option(BUILD_SHARED_LIBS "Build shared library" ON)

# Emscripten's reusable output is a static archive that is linked into the
# application's final .wasm module. Native shared-library packaging and ELF
# linker options are not applicable to that output.
if(EMSCRIPTEN AND BUILD_SHARED_LIBS)
    message(STATUS "Emscripten requires a static ffmpeg-kit archive; disabling BUILD_SHARED_LIBS")
    set(BUILD_SHARED_LIBS OFF CACHE BOOL "Build shared library" FORCE)
endif()

set(FFMPEG_KIT_BUILD_DATE "" CACHE STRING "Build date override")
set(FFMPEG_KIT_BUNDLE_TYPE "" CACHE STRING "Bundle type override")
set(FFMPEG_KIT_VERSION "" CACHE STRING "FFmpegKit version override")
# Used verbatim as SemVer build metadata when set (e.g. g1a2b3c4); default is git HEAD.
set(FFMPEG_KIT_SOURCE_REVISION "" CACHE STRING "Short source revision override (default: git HEAD)")

# Define Paths
set(FFMPEG_BUILD_DIR "" CACHE PATH "Path to FFmpeg build directory (libs)")
set(DEPENDENCY_BUILD_DIR "" CACHE PATH "Path to dependency install directory")

if(NOT FFMPEG_BUILD_DIR OR NOT EXISTS "${FFMPEG_BUILD_DIR}/include/config.h")
    message(FATAL_ERROR "FFMPEG_BUILD_DIR is invalid. It must contain include/config.h")
endif()

if(NOT FFMPEG_BUILD_DIR OR NOT EXISTS "${FFMPEG_BUILD_DIR}/include/config_components.h")
    message(FATAL_ERROR "FFMPEG_BUILD_DIR is invalid. It must contain include/config_components.h")
endif()

if(NOT FFMPEG_KIT_BUILD_DATE)
    string(TIMESTAMP FFMPEG_KIT_BUILD_DATE "%Y%m%dT%H%M%SZ" UTC)
endif()

# Distinguish builds that share a numeric version with SemVer build metadata
# (+g<short-hash>[.dirty]); build metadata does not affect version ordering.
# Runtime-only: used for the compiled-in getVersion() string. Release tags,
# titles, artifact names and package versions use the numeric version.
set(FFMPEG_KIT_FULL_VERSION "${FFMPEG_KIT_VERSION}")
if(FFMPEG_KIT_VERSION AND NOT FFMPEG_KIT_VERSION MATCHES "\\+")
    set(_ffmpeg_kit_revision "${FFMPEG_KIT_SOURCE_REVISION}")
    if(NOT _ffmpeg_kit_revision)
        find_package(Git QUIET)
        if(GIT_FOUND)
            execute_process(
                COMMAND "${GIT_EXECUTABLE}" rev-parse --short=7 HEAD
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                OUTPUT_VARIABLE _ffmpeg_kit_revision
                OUTPUT_STRIP_TRAILING_WHITESPACE
                ERROR_QUIET
                RESULT_VARIABLE _ffmpeg_kit_git_result)
            if(_ffmpeg_kit_git_result EQUAL 0 AND _ffmpeg_kit_revision)
                set(_ffmpeg_kit_revision "g${_ffmpeg_kit_revision}")
                # File-mode-only changes (common on WSL/Windows checkouts) are not content changes.
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" -c core.fileMode=false diff --quiet HEAD --
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    RESULT_VARIABLE _ffmpeg_kit_dirty
                    ERROR_QUIET)
                if(NOT _ffmpeg_kit_dirty EQUAL 0)
                    string(APPEND _ffmpeg_kit_revision ".dirty")
                endif()
                # Re-run configure after commits or checkouts so the revision does not go stale.
                execute_process(
                    COMMAND "${GIT_EXECUTABLE}" rev-parse --absolute-git-dir
                    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                    OUTPUT_VARIABLE _ffmpeg_kit_git_dir
                    OUTPUT_STRIP_TRAILING_WHITESPACE
                    ERROR_QUIET)
                if(_ffmpeg_kit_git_dir AND EXISTS "${_ffmpeg_kit_git_dir}/logs/HEAD")
                    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
                        "${_ffmpeg_kit_git_dir}/logs/HEAD")
                endif()
            else()
                set(_ffmpeg_kit_revision "")
            endif()
        endif()
    endif()
    if(_ffmpeg_kit_revision)
        set(FFMPEG_KIT_FULL_VERSION "${FFMPEG_KIT_VERSION}+${_ffmpeg_kit_revision}")
    else()
        message(STATUS "FFmpegKit source revision unavailable; version has no build metadata")
    endif()
endif()
message(STATUS "FFmpegKit version: ${FFMPEG_KIT_FULL_VERSION}, build date: ${FFMPEG_KIT_BUILD_DATE}")

if(NOT FFMPEG_KIT_BUNDLE_TYPE)
    set(FFMPEG_KIT_BUNDLE_TYPE "custom")
endif()

ffmpegkit_prepare_sources(KIT_SOURCES KIT_HEADERS)

# Keep the browser-only Fetch transport out of native target source lists.
if(NOT EMSCRIPTEN)
    list(REMOVE_ITEM KIT_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/src/ffmpegkit_wasm_http_io.c")
endif()

# =============================================================================
# 4. DEPENDENCY MANAGEMENT: Library Resolution & Linking
# =============================================================================
# - Create ffmpegkit target with forced includes for TLS/assert overrides
# - Configure pkg-config for FFmpeg library detection
# - Define library resolution functions for cross-platform compatibility
# - Handle optional dependencies (libplacebo, TensorFlow, OpenVINO)
# - Fix broken include paths in generated pkg-config files
# ==============================================================================
add_library(ffmpegkit ${KIT_SOURCES} ${KIT_HEADERS})

target_compile_options(ffmpegkit PRIVATE
    "-include${CMAKE_CURRENT_SOURCE_DIR}/src/ffmpeg_tls.h"
    "-include${CMAKE_CURRENT_SOURCE_DIR}/src/ffmpeg_kit_assert_override.h"
)

set_source_files_properties(
    ${KIT_SOURCES}
    PROPERTIES COMPILE_OPTIONS "-Wno-attributes"
)

ffmpegkit_configure_dependencies(ffmpegkit BUNDLE_LIBRARIES)
set(FFMPEGKIT_BUNDLE_MANIFEST_LIBRARIES ${BUNDLE_LIBRARIES})

# Do NOT rewrite BUNDLE_LIBRARIES here.
#
# For iOS, LZMA rewriting must happen exactly once, later in the final static
# link branch, after FFMPEG_STATIC_LIBS has been constructed and after the full
# FFmpeg + dependency archive list has been deduplicated.
#
# Rewriting here can cause:
#   - original FFmpeg archives to be linked later without rewriting
#   - original dependency archives to reappear through separate link paths
#   - duplicate symbols when both original and staged archives reach ld

# =============================================================================
# 5. TARGET CONFIGURATION: Compiler Flags & Platform Hardening
# =============================================================================
# - Set compiler standards, include directories, and optimization flags
# - Define preprocessor macros for FFmpeg compatibility
# - Apply platform-specific security hardening (DEP, ASLR, stack protection)
# - Configure Windows/MinGW, Linux, and Android-specific settings
# ==============================================================================
target_include_directories(ffmpegkit PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${FFMPEG_BUILD_DIR}/include"
)

link_directories("${FFMPEG_BUILD_DIR}/lib")
target_include_directories(ffmpegkit PUBLIC ${FFMPEG_INCLUDE_DIRS})

# Set C++ Standard to 17 (Required by prebuilt GoogleTest headers)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

target_compile_options(ffmpegkit PRIVATE -Os -ffunction-sections -fdata-sections)
target_compile_features(ffmpegkit PRIVATE cxx_std_17)

target_compile_definitions(ffmpegkit PRIVATE
    HAVE_CONFIG_H
    __STDC_CONSTANT_MACROS
    __STDC_LIMIT_MACROS
    __STDC_FORMAT_MACROS
)

target_compile_definitions(ffmpegkit PUBLIC
    FFMPEG_KIT_BUILD_DATE="${FFMPEG_KIT_BUILD_DATE}"
    FFMPEG_KIT_BUNDLE_TYPE="${FFMPEG_KIT_BUNDLE_TYPE}"
    FFMPEG_KIT_VERSION="${FFMPEG_KIT_FULL_VERSION}"
)

if(EMSCRIPTEN)
    target_compile_definitions(ffmpegkit PRIVATE
        TARGET_OS_WASM
        WASM
    )

    # These settings are part of the ABI used by the WASM dependency build.
    # Keep them on the target as well so direct CMake builds remain compatible.
    target_compile_options(ffmpegkit PRIVATE
        -pthread
        -fwasm-exceptions
        "-sSUPPORT_LONGJMP=wasm"
    )
elseif(WIN32)
    set(CMAKE_WINDOWS_EXPORT_ALL_SYMBOLS ON)

    target_compile_definitions(ffmpegkit PRIVATE
        _WIN32 WIN32 TARGET_OS_WINDOWS FFMPEG_KIT_WINDOWS
        FFMPEG_KIT_BUILDING_DLL
    )

    if(MINGW)
        target_compile_definitions(ffmpegkit PRIVATE
            _WIN32_WINNT=0x0600
            _FORTIFY_SOURCE=2
        )

        target_include_directories(ffmpegkit PRIVATE
            "${DEPENDENCY_BUILD_DIR}/include"
        )

        target_compile_options(ffmpegkit PRIVATE
            -fstack-protector-strong
        )

        target_link_options(ffmpegkit PRIVATE 
            "-v"
            "-static-libgcc" 
            "-static-libstdc++" 
            "-Wl,--enable-runtime-pseudo-reloc"
            "-Wl,-u,__mingw_raise_matherr"
            "-Wl,--exclude-libs,libstdc++.a"
            "-Wl,--exclude-libs,libgcc.a"
            "-Wl,--exclude-libs,libgomp.a"
            "-Wl,--exclude-libs,libssp.a"
            "-Wl,--nxcompat"        # Data Execution Prevention (DEP)
            "-Wl,--dynamicbase"     # ASLR
            "-Wl,--high-entropy-va"   # 64-bit ASLR
            "-Wl,--enable-auto-import"
            "-Wl,--allow-multiple-definition"
            "-Wl,--stack,16777216"
        )

        target_compile_options(ffmpegkit PRIVATE
            "-mstackrealign"
            "-mpreferred-stack-boundary=4"
        )

        if(BUILD_TESTS)
            # ffmpegkit_tests uses C++ internals and av_log, which the
            # dllexport-annotated C API alone does not export (tests only).
            target_link_options(ffmpegkit PRIVATE "-Wl,--export-all-symbols")
        endif()
    endif()
elseif(CMAKE_SYSTEM_NAME MATCHES "Linux")
    target_compile_definitions(ffmpegkit PRIVATE TARGET_OS_LINUX _FORTIFY_SOURCE=2)

    # Compilation flags for hardening
    target_compile_options(ffmpegkit PRIVATE
        -fstack-protector-strong
        -fvisibility=default
        -fPIC
    )

    # Linker hardening (RELRO and Bind Now)
    target_link_options(ffmpegkit PRIVATE
        "-Wl,-z,relro"
        "-Wl,-z,now"
        "-Wl,-z,noexecstack"
        "-Wl,--warn-common"
        "-Wl,--no-warn-mismatch"
    )

    find_path(ALSA_INCLUDE_DIR
        NAMES alsa/asoundlib.h
        PATHS
            "${DEPENDENCY_BUILD_DIR}/include"
            "${FFMPEG_BUILD_DIR}/include"
            /usr/include
            /usr/local/include
    )
    find_library(ALSA_LIBRARY
        NAMES asound libasound.a libasound.a.2 libasound.so libasound.so.2 libasound.so.2.0.0
        PATHS
            "${DEPENDENCY_BUILD_DIR}/lib"
            "${FFMPEG_BUILD_DIR}/lib"
            /usr/lib64
            /usr/lib
            /usr/local/lib64
            /usr/local/lib
    )
    if(ALSA_INCLUDE_DIR AND ALSA_LIBRARY)
        set(ALSA_LIBRARIES "${ALSA_LIBRARY}")
        set(ALSA_INCLUDE_DIRS "${ALSA_INCLUDE_DIR}")
        target_link_libraries(ffmpegkit PRIVATE
            ${ALSA_LIBRARIES}
            -lpthread
            -lm
            -ldl
        )
        target_include_directories(ffmpegkit PRIVATE ${ALSA_INCLUDE_DIRS})
    else()
        message(FATAL_ERROR "ALSA not found. Checked DEPENDENCY_BUILD_DIR='${DEPENDENCY_BUILD_DIR}', FFMPEG_BUILD_DIR='${FFMPEG_BUILD_DIR}', and system paths")
    endif()

    # Allow libffmpegkit.so to find bundled Linux dependencies in the same
    # directory it is installed into (Flutter bundle's lib/ folder).
    set_target_properties(ffmpegkit PROPERTIES
        INSTALL_RPATH "$ORIGIN:$ORIGIN/pulseaudio"
        BUILD_WITH_INSTALL_RPATH TRUE
    )
elseif(ANDROID)
    # ffplay_dir.c needs private FFmpeg headers such as libavutil/dynarray.h.
    if(FFMPEG_SRC_DIR)
        target_include_directories(ffmpegkit PRIVATE "${FFMPEG_SRC_DIR}")
    endif()

    # Define Android-specific macros for source code compatibility
    target_compile_definitions(ffmpegkit PRIVATE
        TARGET_OS_ANDROID
        __ANDROID_API__=${ANDROID_NATIVE_API_LEVEL}
        _FORTIFY_SOURCE=2
    )

    # Link essential Android system libraries
    target_link_libraries(ffmpegkit PRIVATE
        log
        android
        jnigraphics
        m
        atomic
        dl
    )

    # Android-specific hardening and visibility
    target_compile_options(ffmpegkit PRIVATE
        -fstack-protector-strong
        -fvisibility=default
        -fPIC
    )

    # Linker flags for Android (using LLD)
    target_link_options(ffmpegkit PRIVATE
        "-Wl,-z,relro"
        "-Wl,-z,now"
        "-Wl,-z,noexecstack"
        "-Wl,--warn-shared-textrel"
        "-Wl,--fatal-warnings"
        "-Wl,--allow-multiple-definition"
        "-Wl,--as-needed"
        # "-Wl,--verbose"
    )
    ffmpegkit_configure_android_static_cxx_runtime(
        ffmpegkit
        ANDROID_CXX_STATIC_LIBRARY
        ANDROID_CXXABI_STATIC_LIBRARY
    )
elseif(APPLE)
    # iOS/macOS platform configuration
    target_compile_definitions(ffmpegkit PRIVATE TARGET_OS_APPLE _FORTIFY_SOURCE=2)

    target_compile_options(ffmpegkit PRIVATE
        -fstack-protector-strong
        -fvisibility=default
    )

    if(CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        target_link_libraries(ffmpegkit PRIVATE
            "-framework ForceFeedback"
            "-framework Carbon"
            "-framework AppKit"
            "-framework OpenGL"
            "-framework DiskArbitration"
            "-framework IOKit"
        )
    elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        target_link_libraries(ffmpegkit PRIVATE
            "-framework OpenGLES"
            "-framework UIKit"
            "-framework CoreMotion"
        )
    elseif(CMAKE_SYSTEM_NAME STREQUAL "tvOS")
        target_link_libraries(ffmpegkit PRIVATE
            "-framework UIKit"
            "-framework OpenGLES"
        )
    endif()

    target_link_libraries(ffmpegkit PRIVATE
        "-ObjC"
        "-framework AudioToolbox"
        "-framework AVFoundation"
        "-framework CoreAudio"
        "-framework Foundation"
        "-framework QuartzCore"
        "-framework CoreGraphics"
        "-framework CoreMedia"
        "-framework CoreImage"
        "-framework CoreVideo"
        "-framework CoreText"
        "-framework Metal"
        "-framework Security"
        "-framework VideoToolbox"
        "-framework Accelerate"
        "-framework GameController"
        "-framework CoreHaptics"
        "-lresolv"
    )

    # macOS can use SDK libiconv. iOS full/static bundles should use the
    # resolved static libiconv.a from BUNDLE_LIBRARIES instead. Keeping raw
    # -liconv on iOS can reintroduce /usr/lib/libiconv.dylib.
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
        target_link_libraries(ffmpegkit PRIVATE "-liconv")
    endif()

    target_link_options(ffmpegkit PRIVATE
        "-v"
        # "-ld_classic"
        "-Wl,-w"
        "-Wl,-dead_strip"
        "-Wl,-twolevel_namespace"
    )
endif()

# =============================================================================
# 6. LINKING & SCRIPTS: Library Integration & Build Automation
# =============================================================================
# - Configure static vs dynamic linking with proper dependency ordering
# - Generate linker scripts to control symbol visibility
# - Execute post-build scripts for library bundling and merging
# - Handle platform-specific linking requirements (whole-archive, etc.)
# ==============================================================================
option(FFMPEG_STATIC "Link against static FFmpeg libraries" ON)

target_link_directories(ffmpegkit PRIVATE "${FFMPEG_BUILD_DIR}/lib")

if(BUILD_SHARED_LIBS)
    target_compile_definitions(ffmpegkit PRIVATE DLL_EXPORT PIC)

    if(NOT APPLE AND NOT EMSCRIPTEN)
        # Darwin dylibs error on undefined symbols by default; no flag needed.
        # Linux shared libs require this opt-in.
        target_link_options(ffmpegkit PRIVATE -Wl,--no-undefined)
    endif()

    if(FFMPEG_STATIC)
        # Static Link Path: Use absolute paths and whole-archive to prevent symbol stripping
        set(FFMPEG_STATIC_LIBS
            "${FFMPEG_BUILD_DIR}/lib/libavdevice.a"
            "${FFMPEG_BUILD_DIR}/lib/libavfilter.a"
            "${FFMPEG_BUILD_DIR}/lib/libavformat.a"
            "${FFMPEG_BUILD_DIR}/lib/libavcodec.a"
            "${FFMPEG_BUILD_DIR}/lib/libswresample.a"
            "${FFMPEG_BUILD_DIR}/lib/libswscale.a"
            "${FFMPEG_BUILD_DIR}/lib/libavutil.a"
        )

        if(MINGW)
            # append_mingw_shared_cxx_runtime_dlls(BUNDLE_LIBRARIES)
            replace_mingw_runtime_imports_with_static(BUNDLE_LIBRARIES)
            # move_mingw_pthread_win32_shared_to_tail(BUNDLE_LIBRARIES)

            target_link_libraries(ffmpegkit PRIVATE
                # 1. CRT and threading - must resolve before anything else
                "-Wl,-Bstatic"
                "-lstdc++"
                "-lgcc"
                "-lwinpthread"
                "-Wl,-Bdynamic"

                # 2. FFmpeg core - whole-archive to prevent dead-stripping of
                #    codecs and muxers that are referenced only by string tables
                "-Wl,--whole-archive"
                ${FFMPEG_STATIC_LIBS}
                "-Wl,--no-whole-archive"

                # 3. External dependency libs from pkg-config (SDL2, openmpt, rist,
                #    etc.) - grouped to resolve circular references between them.
                #    This is the block that was previously misplaced after -Bdynamic.
                "-Wl,--start-group"
                ${BUNDLE_LIBRARIES}
                "-Wl,--end-group"

                # 4. Windows system DLLs - always dynamic, always last
                "-lkernel32"
                "-ladvapi32"
                "-luser32"
                "-lole32"
                "-lshlwapi"
                "-lbcrypt"
                "-lws2_32"
                "-lpsapi"
            )
        elseif(CMAKE_SYSTEM_NAME MATCHES "Linux")
            target_link_libraries(ffmpegkit PRIVATE
                "-Wl,--whole-archive"
                ${FFMPEG_STATIC_LIBS}
                ${ALSA_LIBRARIES}
                "-Wl,--no-whole-archive"
                ${BUNDLE_LIBRARIES}
            )
        elseif(ANDROID)
            ffmpegkit_filter_android_bundle_libraries(BUNDLE_LIBRARIES ANDROID_BUNDLE_LIBRARIES)

            target_link_libraries(ffmpegkit PRIVATE
                "-Wl,--whole-archive"
                ${FFMPEG_STATIC_LIBS}
                "-Wl,--no-whole-archive"
                "-Wl,-plugin-opt=-emulated-tls=1"
                ${ANDROID_BUNDLE_LIBRARIES}
                "${ANDROID_CXX_STATIC_LIBRARY}"
                "${ANDROID_CXXABI_STATIC_LIBRARY}"
            )
            set(FFMPEGKIT_BUNDLE_MANIFEST_LIBRARIES ${ANDROID_BUNDLE_LIBRARIES})
        elseif(APPLE)
            if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
                include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FfmpegKitiOSStripLzma.cmake")

                set(APPLE_IOS_STATIC_LINK_LIBS
                    ${FFMPEG_STATIC_LIBS}
                    ${BUNDLE_LIBRARIES}
                )

                # Critical:
                # Deduplicate before rewriting so the final link line cannot
                # contain both an original archive and its staged rewritten copy.
                ffmpegkit_dedupe_link_list(APPLE_IOS_STATIC_LINK_LIBS)

                # Rewrites only .a archives and passes frameworks/.tbd/flags through.
                # This must run on the final deduped iOS static link list.
                rewrite_lzma_archives_for_ios(
                    "${APPLE_IOS_STATIC_LINK_LIBS}"
                    APPLE_IOS_STATIC_LINK_LIBS
                )

                target_link_libraries(ffmpegkit PRIVATE
                    ${APPLE_IOS_STATIC_LINK_LIBS}
                )
            else()
                target_link_libraries(ffmpegkit PRIVATE
                    ${FFMPEG_STATIC_LIBS}
                    ${BUNDLE_LIBRARIES}
                )
            endif()
        else()
            target_link_libraries(ffmpegkit PRIVATE
                ${FFMPEG_STATIC_LIBS}
                ${BUNDLE_LIBRARIES}
            )
        endif()
    else()
        if(MINGW)
            target_link_libraries(ffmpegkit PRIVATE 
                "-Wl,--start-group"
                ${BUNDLE_LIBRARIES}
                "pthread"
                "ws2_32" 
                "bcrypt"
                "psapi"
                "-Wl,--end-group"
            )
        else()
            target_link_libraries(ffmpegkit PRIVATE ${BUNDLE_LIBRARIES})
        endif()
    endif()

    # Append platform-specific trailing dependencies
    if(ANDROID)
        target_link_libraries(ffmpegkit PRIVATE OpenSLES)
    endif()

    # Linker Script. Match RTTI owned by FFmpegKit/Json classes with raw ABI
    # prefixes; demangled wildcards also match STL templates containing them.
    # Ensure JNI symbols are kept global in the version script.
    set(LINKER_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-linker-script.map")
    file(WRITE ${LINKER_SCRIPT} "
{
    global:
        av*;
        swr*;
        sws*;
        ffmpeg*;
        ffprobe*;
        ffplay*;
        session*;
        media_information*;
        stream_information*;
        chapter*;
        Java_*;
        JNI_OnLoad;
        ffplay_kit_session_get_video_width;
        ffplay_kit_session_get_video_height;
        _ZTIN9ffmpegkit*;
        _ZTSN9ffmpegkit*;
        _ZTVN9ffmpegkit*;
        _ZTIN4Json*;
        _ZTSN4Json*;
        _ZTVN4Json*;
        extern \"C++\" {
            ffmpegkit::*;
            Json::*;
        };
    local:
        *;
};
")

    if(NOT APPLE AND NOT EMSCRIPTEN)
        # --version-script is ELF/GNU ld only; macOS uses -exported_symbols_list instead.
        target_link_options(ffmpegkit PRIVATE "-Wl,--version-script=${LINKER_SCRIPT}")
    elseif(APPLE)
        # Darwin exported symbols allow-list.
        #
        # Export the low-level embedded CLI C APIs as well as the higher-level
        # ffmpeg-kit C API. Keep the underscore delimiter in these patterns:
        # _ffmpeg_* matches ffmpeg_init/ffmpeg_run/ffmpeg_kit_* but does not
        # match private symbols such as _ffmpegkit_lzma_*.
        set(APPLE_EXPORTED_SYMBOLS "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit-exported-symbols.txt")
        file(WRITE "${APPLE_EXPORTED_SYMBOLS}" "
_ffmpeg_*
_ffprobe_*
_ffplay_*
_ffplay_kit_session_get_video_width
_ffplay_kit_session_get_video_height
_media_information*
_stream_information*
_chapter*
_session*
_Java_*
__ZN9ffmpegkit*
__ZTIN9ffmpegkit*
__ZTSN9ffmpegkit*
__ZTVN9ffmpegkit*
__ZN4Json*
__ZTIN4Json*
__ZTSN4Json*
__ZTVN4Json*
")

        target_link_options(ffmpegkit PRIVATE
            "-Wl,-exported_symbols_list,${APPLE_EXPORTED_SYMBOLS}"
        )
    endif()

    if(APPLE AND CMAKE_SYSTEM_NAME STREQUAL "iOS")
        include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FfmpegKitiOSStripLzma.cmake")
        ffmpegkit_add_final_ios_lzma_check(ffmpegkit)
    endif()

    message(DEBUG "BUNDLE_LIBRARIES: ${BUNDLE_LIBRARIES}")
    message(DEBUG "FFMPEGKIT_BUNDLE_MANIFEST_LIBRARIES: ${FFMPEGKIT_BUNDLE_MANIFEST_LIBRARIES}")

    # Bundling Manifest (Requires shared-library.sh)
    add_custom_command(TARGET ffmpegkit POST_BUILD
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/shared-library.sh" "${FFMPEG_BUILD_DIR}" "\"${FFMPEGKIT_BUNDLE_MANIFEST_LIBRARIES}\""
        COMMENT "Generating bundle manifest for shared dependencies..."
    )
else()
    set(OUTPUT_LIB "$<TARGET_FILE:ffmpegkit>")
    add_custom_command(TARGET ffmpegkit POST_BUILD
        COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/scripts/static-library.sh"
                "${OUTPUT_LIB}"
                "${CMAKE_AR}"
                "${CMAKE_RANLIB}"
                "${FFMPEG_BUILD_DIR}"
                "\"${BUNDLE_LIBRARIES}\""
        COMMENT "Merging static libraries into monolithic archive..."
    )
endif()

if(EMSCRIPTEN)
    set(FFMPEGKIT_WASM_HTTP_TEST_EXPORTS "")
    set_property(SOURCE src/ffmpegkit_wasm_http_io.c APPEND PROPERTY
        COMPILE_OPTIONS -Wframe-larger-than=2048 -Werror=frame-larger-than)
    if(FFMPEGKIT_WASM_HTTP_TEST_HOOKS)
        target_sources(ffmpegkit PRIVATE tests/wasm_streaming/completion-callback-probe.c)
        set(FFMPEGKIT_WASM_HTTP_TEST_EXPORTS
            ",_ffmpeg_kit_test_http_io_heap_start,_ffmpeg_kit_test_http_io_heap_status,_ffmpeg_kit_test_http_io_heap_snapshot,_ffmpeg_kit_test_http_io_wait_start,_ffmpeg_kit_test_http_io_wait_status,_ffmpeg_kit_test_http_io_wait_elapsed,_ffmpeg_kit_test_http_io_admission_start,_ffmpeg_kit_test_http_io_admission_status,_ffmpeg_kit_test_http_io_admission_elapsed,_ffmpeg_kit_test_http_io_session_magic,_ffmpeg_kit_test_http_io_stream_start,_ffmpeg_kit_test_http_io_stream_status,_ffmpeg_kit_test_http_io_stream_eio,_ffmpeg_kit_test_http_io_stream_eof,_ffmpeg_kit_test_http_io_stream_erange,_ffmpeg_kit_test_http_io_stream_invaliddata,_ffmpeg_kit_test_http_io_close_callback_contract,_ffmpeg_kit_test_http_io_fetch_trap")
        set_property(SOURCE src/ffmpegkit_wasm_http_io.c APPEND PROPERTY
            COMPILE_DEFINITIONS FFMPEG_KIT_TEST_HOOKS)
        string(APPEND FFMPEGKIT_WASM_HTTP_TEST_EXPORTS
            ",_ffmpeg_kit_test_completion_start,_ffmpeg_kit_test_completion_count")
    endif()
    if(BUILD_TESTS)
        set(FFMPEGKIT_WASM_TEST_EXPORTS ",_ffmpeg_kit_test_emit_log_with_session_id,_ffmpeg_kit_test_emit_statistics_with_session_id,_ffmpeg_kit_test_emit_ffmpeg_completion_with_session_id,_ffmpeg_kit_test_process_wasm_callback_queue")
    else()
        set(FFMPEGKIT_WASM_TEST_EXPORTS "")
    endif()

    # A static archive is useful to native Emscripten consumers, but browsers
    # need a final linked module and its JavaScript loader. Explicitly rooting
    # the initialization API pulls in the wrapper object; its remaining public
    # C APIs are marked used/default-visible and become WebAssembly exports.
    set(FFMPEGKIT_WASM_ENTRY "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit_wasm_entry.cpp")
    file(WRITE "${FFMPEGKIT_WASM_ENTRY}"
        "extern \"C\" void ffmpegkit_wasm_link_anchor(void) {}\n")

    add_executable(ffmpegkit_wasm "${FFMPEGKIT_WASM_ENTRY}")
    add_dependencies(ffmpegkit_wasm ffmpegkit)
    target_link_libraries(ffmpegkit_wasm PRIVATE
        ffmpegkit
    )
    target_link_options(ffmpegkit_wasm PRIVATE
        --no-entry
        -pthread
        "-sFETCH=1"
        -fwasm-exceptions
        "-Wl,--allow-multiple-definition"
        "-sSUPPORT_LONGJMP=wasm"
        "-sMODULARIZE=1"
        "-sEXPORT_ES6=1"
        "-sEXPORT_NAME=createFFmpegKit"
        "-sENVIRONMENT=${FFMPEG_KIT_WASM_ENVIRONMENT}"
        "-sINITIAL_MEMORY=${FFMPEG_KIT_WASM_INITIAL_MEMORY}"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sALLOW_TABLE_GROWTH=1"
        "-sPTHREAD_POOL_SIZE=${FFMPEG_KIT_WASM_PTHREAD_POOL_SIZE}"
        "-sDEFAULT_PTHREAD_STACK_SIZE=${FFMPEG_KIT_WASM_PTHREAD_STACK_SIZE}"
        "-sFORCE_FILESYSTEM=1"
        "-sEXPORTED_FUNCTIONS=_malloc,_free,_ffmpeg_kit_initialize,_ffplay_kit_execute_async,_ffplay_kit_create_session,_ffplay_kit_close_session,_ffplay_kit_session_execute_async,_ffplay_kit_session_seek,_ffplay_kit_session_start,_ffplay_kit_session_pause,_ffplay_kit_session_resume,_ffplay_kit_session_stop,_ffplay_kit_session_get_position,_ffplay_kit_session_get_duration,_ffplay_kit_session_is_playing,_ffplay_kit_session_is_paused,_ffplay_kit_session_set_volume,_ffplay_kit_session_get_video_width,_ffplay_kit_session_get_video_height,_ffplay_kit_session_list_show_chapters,_ffplay_kit_session_list_show_files,_ffplay_kit_session_list_hide,_ffplay_kit_session_list_move,_ffplay_kit_session_list_choose,_ffplay_kit_session_list_search,_ffplay_kit_session_list_tap,_ffplay_kit_session_list_is_visible,_ffplay_kit_session_get_current_input,_ffplay_kit_get_frame_buffer_size,_ffplay_kit_copy_frame${FFMPEGKIT_WASM_TEST_EXPORTS}${FFMPEGKIT_WASM_HTTP_TEST_EXPORTS}"
        "-sEXPORTED_RUNTIME_METHODS=ccall,cwrap,UTF8ToString,stringToNewUTF8,HEAPU8,HEAPU32,HEAPF32,getValue,setValue,lengthBytesUTF8,stringToUTF8,writeArrayToMemory,FS"
    )
    set_target_properties(ffmpegkit_wasm PROPERTIES
        OUTPUT_NAME "ffmpegkit"
        SUFFIX ".mjs"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
    )
endif()

# Inspect only the final linked shared object. Emscripten's ffmpegkit target is
# an intermediate archive; its browser-facing export table is ffmpegkit.wasm.
if(FFMPEGKIT_VERIFY_BINARY_EXPORTS)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    if(FFMPEGKIT_VERIFY_FULL_GPL_ACCEPTANCE AND BUILD_TESTS)
        message(FATAL_ERROR "Full-GPL export acceptance requires BUILD_TESTS=OFF")
    endif()

    file(STRINGS "${FFMPEG_BUILD_DIR}/include/config.h" FFMPEGKIT_GPL_CONFIG
        REGEX "^#define CONFIG_GPL [01]$")
    file(STRINGS "${FFMPEG_BUILD_DIR}/include/config.h" FFMPEGKIT_NONFREE_CONFIG
        REGEX "^#define CONFIG_NONFREE [01]$")
    if(FFMPEGKIT_NONFREE_CONFIG MATCHES " 1$")
        set(FFMPEGKIT_EXPORT_LICENSE nonfree)
    elseif(FFMPEGKIT_GPL_CONFIG MATCHES " 1$")
        set(FFMPEGKIT_EXPORT_LICENSE gpl)
    else()
        set(FFMPEGKIT_EXPORT_LICENSE lgpl)
    endif()
    if(CMAKE_INSTALL_PREFIX MATCHES "(^|[-/])small([-./]|$)")
        set(FFMPEGKIT_EXPORT_SIZE small)
    else()
        set(FFMPEGKIT_EXPORT_SIZE not-small)
    endif()

    if(EMSCRIPTEN)
        set(FFMPEGKIT_EXPORT_PLATFORM wasm)
        set(FFMPEGKIT_EXPORT_ARCH wasm32)
        set(FFMPEGKIT_EXPORT_BINARY "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit.wasm")
        set(FFMPEGKIT_EXPORT_TARGET ffmpegkit_wasm)
    elseif(ANDROID)
        set(FFMPEGKIT_EXPORT_PLATFORM android)
        set(FFMPEGKIT_EXPORT_ARCH "${CMAKE_ANDROID_ARCH_ABI}")
        if(NOT FFMPEGKIT_EXPORT_ARCH)
            set(FFMPEGKIT_EXPORT_ARCH "${ANDROID_ABI}")
        endif()
        if(FFMPEGKIT_EXPORT_ARCH STREQUAL "arm64-v8a")
            set(FFMPEGKIT_EXPORT_ARCH aarch64)
        elseif(FFMPEGKIT_EXPORT_ARCH STREQUAL "armeabi-v7a")
            set(FFMPEGKIT_EXPORT_ARCH armv7a)
        endif()
        set(FFMPEGKIT_EXPORT_BINARY "$<TARGET_FILE:ffmpegkit>")
        set(FFMPEGKIT_EXPORT_TARGET ffmpegkit)
    elseif(WIN32)
        set(FFMPEGKIT_EXPORT_PLATFORM windows)
        set(FFMPEGKIT_EXPORT_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
        set(FFMPEGKIT_EXPORT_BINARY "$<TARGET_FILE:ffmpegkit>")
        set(FFMPEGKIT_EXPORT_TARGET ffmpegkit)
    elseif(APPLE)
        set(FFMPEGKIT_EXPORT_PLATFORM apple)
        set(FFMPEGKIT_EXPORT_ARCH "${CMAKE_OSX_ARCHITECTURES}")
        if(FFMPEGKIT_EXPORT_ARCH STREQUAL "arm64")
            set(FFMPEGKIT_EXPORT_ARCH aarch64)
        endif()
        if(CMAKE_OSX_PLATFORM STREQUAL "iphonesimulator")
            set(FFMPEGKIT_EXPORT_APPLE_PLATFORM ios-simulator)
        elseif(CMAKE_OSX_PLATFORM STREQUAL "ios")
            set(FFMPEGKIT_EXPORT_APPLE_PLATFORM ios)
        elseif(CMAKE_OSX_PLATFORM STREQUAL "appletvsimulator")
            set(FFMPEGKIT_EXPORT_APPLE_PLATFORM tvos-simulator)
        elseif(CMAKE_OSX_PLATFORM STREQUAL "appletvos")
            set(FFMPEGKIT_EXPORT_APPLE_PLATFORM tvos)
        elseif(CMAKE_OSX_PLATFORM STREQUAL "macos")
            set(FFMPEGKIT_EXPORT_APPLE_PLATFORM macos)
        else()
            message(FATAL_ERROR "Unknown Apple platform for export verification: ${CMAKE_OSX_PLATFORM}")
        endif()
        set(FFMPEGKIT_EXPORT_BINARY "$<TARGET_FILE:ffmpegkit>")
        set(FFMPEGKIT_EXPORT_TARGET ffmpegkit)
    else()
        set(FFMPEGKIT_EXPORT_PLATFORM linux)
        set(FFMPEGKIT_EXPORT_ARCH "${CMAKE_SYSTEM_PROCESSOR}")
        set(FFMPEGKIT_EXPORT_BINARY "$<TARGET_FILE:ffmpegkit>")
        set(FFMPEGKIT_EXPORT_TARGET ffmpegkit)
    endif()

    if(NOT FFMPEGKIT_EXPORT_ARCH)
        message(FATAL_ERROR "Cannot determine the final binary architecture for export verification")
    endif()
    if(NOT EMSCRIPTEN AND NOT BUILD_SHARED_LIBS)
        message(FATAL_ERROR "Binary export verification requires a shared native ffmpegkit target")
    endif()

    set(FFMPEGKIT_EXPORT_VERIFY_ARGS
        --platform "${FFMPEGKIT_EXPORT_PLATFORM}"
        --binary "${FFMPEGKIT_EXPORT_BINARY}"
        --bundle "${FFMPEG_KIT_BUNDLE_TYPE}"
        --license "${FFMPEGKIT_EXPORT_LICENSE}"
        --size "${FFMPEGKIT_EXPORT_SIZE}"
        --phase linked
        --arch "${FFMPEGKIT_EXPORT_ARCH}"
        --report "${CMAKE_CURRENT_BINARY_DIR}/export-verification/linked-${FFMPEGKIT_EXPORT_PLATFORM}-${FFMPEGKIT_EXPORT_ARCH}.json"
        --ffmpeg-config "${FFMPEG_BUILD_DIR}/include/config.h"
        --cmake-cache "${CMAKE_CURRENT_BINARY_DIR}/CMakeCache.txt")
    if(APPLE)
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --apple-platform "${FFMPEGKIT_EXPORT_APPLE_PLATFORM}")
    endif()
    if(FFMPEGKIT_EXPORT_BASELINE)
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --baseline-exports "${FFMPEGKIT_EXPORT_BASELINE}")
    endif()
    if(FFMPEGKIT_EXPORT_BASELINE_LOADER)
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS
            --baseline-loader "${FFMPEGKIT_EXPORT_BASELINE_LOADER}")
    endif()
    if(FFMPEGKIT_VERIFY_FULL_GPL_ACCEPTANCE)
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --require-acceptance-profile)
    endif()
    if(CMAKE_GENERATOR MATCHES "Makefiles")
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --link-command
            "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/${FFMPEGKIT_EXPORT_TARGET}.dir/link.txt")
    endif()
    if(FFMPEGKIT_EXPORT_PLATFORM STREQUAL "linux" OR FFMPEGKIT_EXPORT_PLATFORM STREQUAL "android")
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --export-control "${LINKER_SCRIPT}")
    elseif(FFMPEGKIT_EXPORT_PLATFORM STREQUAL "apple")
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --export-control "${APPLE_EXPORTED_SYMBOLS}")
    endif()
    if(NOT EMSCRIPTEN)
        list(APPEND FFMPEGKIT_EXPORT_VERIFY_ARGS --bundle-manifest "${CMAKE_CURRENT_BINARY_DIR}/bundle_manifest.txt")
    endif()

    add_custom_command(TARGET ${FFMPEGKIT_EXPORT_TARGET} POST_BUILD
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify-binary-exports.py"
            ${FFMPEGKIT_EXPORT_VERIFY_ARGS}
        COMMENT "Checking final FFmpegKit dynamic exports"
        VERBATIM)
endif()

# Install Hook for Bundled Libs
install(CODE "
    if(EXISTS \"${CMAKE_CURRENT_BINARY_DIR}/bundle_manifest.txt\")
        file(STRINGS \"${CMAKE_CURRENT_BINARY_DIR}/bundle_manifest.txt\" BUNDLE_LIBS)
        foreach(LIB \${BUNDLE_LIBS})
            # Standardize paths for CMake (Backslash to Forward Slash)
            string(REPLACE \"\\\\\" \"/\" LIB_CLEAN \"\${LIB}\")

            if(EXISTS \"\${LIB_CLEAN}\")
                message(STATUS \"Bundling: \${LIB_CLEAN}\")
                if(LIB_CLEAN MATCHES \"\\\\.dll$\")
                    # Windows DLLs go to bin
                    file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/bin\"
                        TYPE SHARED_LIBRARY FILES \"\${LIB_CLEAN}\")
                else()
                    # Linux/Android .so go to lib
                    file(INSTALL DESTINATION \"\${CMAKE_INSTALL_PREFIX}/lib\"
                        TYPE SHARED_LIBRARY FILES \"\${LIB_CLEAN}\")
                endif()
            else()
                message(WARNING \"Bundle source not found: \${LIB_CLEAN}\")
            endif()
        endforeach()
    endif()
")

if(MINGW)
    target_link_libraries(ffmpegkit PRIVATE dbghelp)
endif()

# =============================================================================
# 7. INSTALLATION: Package Distribution Setup
# =============================================================================
# - Install WebAssembly runtime artifacts for Emscripten
# - Install native library, headers, and pkg-config metadata for other targets
# ==============================================================================
if(EMSCRIPTEN)
    install(TARGETS ffmpegkit_wasm
        RUNTIME DESTINATION lib
    )

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit.wasm"
        "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit.worker.mjs"
        DESTINATION lib
        OPTIONAL
    )
else()
    install(TARGETS ffmpegkit
        LIBRARY DESTINATION lib
        ARCHIVE DESTINATION lib
        RUNTIME DESTINATION bin
    )

    set(prefix "${CMAKE_INSTALL_PREFIX}")
    set(exec_prefix "\${prefix}")
    set(libdir "\${exec_prefix}/lib")
    set(includedir "\${prefix}/include")
    # Numeric core version only: pkg-config constraints must not see build metadata.
    set(VERSION "${FFMPEG_KIT_VERSION}")
    set(FFMPEG_KIT_PLATFORM_CFLAGS "")
    set(FFMPEG_KIT_PLATFORM_LIBS "")

    configure_file(
        "src/ffmpegkit.pc.in"
        "ffmpegkit.pc"
        @ONLY
    )

    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/ffmpegkit.pc"
        DESTINATION lib/pkgconfig
    )
endif()

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/src/"
    DESTINATION include
    FILES_MATCHING PATTERN "*.h*"
)

if(BUILD_SHARED_LIBS AND CMAKE_SYSTEM_NAME MATCHES "Linux")
    install(CODE "
        execute_process(
            COMMAND bash \"${CMAKE_CURRENT_SOURCE_DIR}/scripts/normalize-linux-shared-libraries.sh\"
                    \"\${CMAKE_INSTALL_PREFIX}/lib\"
                    \"\\\$ORIGIN:\\\$ORIGIN/pulseaudio\"
            RESULT_VARIABLE NORMALIZE_LINUX_SHARED_LIBRARIES_RESULT
        )
        if(NOT NORMALIZE_LINUX_SHARED_LIBRARIES_RESULT EQUAL 0)
            message(FATAL_ERROR \"Linux shared library normalization failed\")
        endif()
    ")
endif()

# =============================================================================
# 8. TESTING: Unit Test Framework Integration
# =============================================================================
# - Enable testing infrastructure with GoogleTest framework
# - Configure cross-platform test build settings
# - Handle Windows-specific CRT conflicts for test builds
# - Add test directory to build system
# ==============================================================================
if(BUILD_TESTS)
    target_compile_definitions(ffmpegkit PRIVATE FFMPEG_KIT_TEST_HOOKS)
    enable_testing()

    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.17.0.zip
    )

    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)

    # Build GoogleTest as static to avoid exporting runtime symbols and conflicting with libgcc_eh
    if(MINGW)
        set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
        set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    endif()

    FetchContent_MakeAvailable(googletest)

    add_subdirectory(tests)

    install(TARGETS ffmpegkit_tests DESTINATION bin)
endif()
