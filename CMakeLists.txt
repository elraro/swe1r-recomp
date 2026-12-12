cmake_minimum_required(VERSION 3.16)
project(swe1r_recomp C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# swe1r_standalone.exe runs Star Wars Episode I: Racer from src/ alone. Retail's data sections come
# from the player's own SWEP1RCR.EXE at runtime (standalone/standalone_main.c), so launch it with the
# game directory as the working directory.

if (MINGW)
    add_compile_options(
            -Wno-multichar
            -Werror=incompatible-pointer-types
            -Werror=implicit-function-declaration
            # x87-only float math like the original; clang's i686 default is SSE2 math
            -march=pentiumpro
            -mfpmath=387
    )
endif()

include(cmake/Sanitizers.cmake)

if (NOT PYTHON_EXECUTABLE)
    find_package(Python3 COMPONENTS Interpreter REQUIRED)
    set(PYTHON_EXECUTABLE ${Python3_EXECUTABLE})
endif()

option(SWR_STANDALONE_OWNED_GUARDED "Diagnostic: every owned global ends at a guard page (finds reads/writes past it)" OFF)
option(SWR_PORT_LINUX "Build the Linux/SDL3/Vulkan port" OFF)
option(SWR_USE_SYSTEM_VULKAN_HEADERS "Use system Vulkan headers instead of vendored third_party/vulkan/include" OFF)

option(SWR_PORT_WASM "Build the port for a 64-bit target: the game as wasm32, translated to C by wasm2c (BUILD_ANDROID.md)" OFF)

# The SDL3/Vulkan port serves Linux (SWR_PORT_LINUX) and Android (any NDK build, see android/).
# Android builds the same port as libmain.so, the library SDL's Java activity loads.
#
# The game keeps pointers in 32-bit slots (retail data, asset files, the hook table), so it is
# compiled for a 32-bit target only. 32-bit ABIs build it natively. 64-bit ones (arm64-v8a,
# x86_64, a 64-bit Linux) take SWR_PORT_WASM: the game is built for wasm32 (SWR_GUEST, an inner
# build with wasi-sdk), wasm2c turns that into C, and the native side (SDL, Vulkan, files) runs
# it (src/Port/wasm/).
if(SWR_GUEST)
    set(SWR_PORT ON)
elseif(ANDROID)
    set(SWR_PORT ON)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(SWR_PORT_WASM ON)
    endif()
elseif(SWR_PORT_LINUX)
    set(SWR_PORT ON)
else()
    set(SWR_PORT OFF)
    set(SWR_PORT_WASM OFF)
endif()
if(SWR_PORT_WASM AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SWR_PORT_WASM is for 64-bit targets; 32-bit ones build the game natively")
endif()

# Compile flags for the port: Linux builds i686 code with -m32; the NDK's 32-bit ABIs are 32-bit
# already. x87-only float math like the original on x86; ARM has no x87.
set(SWR_PORT_ARCH_FLAGS -fshort-wchar -fsigned-char)
set(SWR_PORT_LINK_FLAGS)
set(SWR_PORT_LINUX_I686 OFF)
if(SWR_PORT_LINUX AND NOT ANDROID AND NOT SWR_GUEST AND NOT SWR_PORT_WASM)
    set(SWR_PORT_LINUX_I686 ON)
    list(APPEND SWR_PORT_ARCH_FLAGS -m32)
    list(APPEND SWR_PORT_LINK_FLAGS -m32)
endif()
if(ANDROID_ABI STREQUAL "x86")
    # The NDK's x86 target turns SSSE3 on, and clang then refuses -mfpmath=387.
    list(APPEND SWR_PORT_ARCH_FLAGS -march=pentiumpro -mno-sse -mfpmath=387)
elseif(SWR_PORT_LINUX_I686)
    list(APPEND SWR_PORT_ARCH_FLAGS -march=pentiumpro -mfpmath=387)
endif()

if(SWR_PORT_WASM)
    include(cmake/WasmPort.cmake)
    return()
endif()

if(SWR_PORT)
    # The smushplay sources are used with the port's patch applied (BUILD_LINUX_PORT.md). Apply it
    # here when the submodule is still pristine, so a fresh clone builds as-is.
    find_package(Git QUIET)
    if(GIT_FOUND AND EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/smushvideo.cpp)
        execute_process(
            COMMAND ${GIT_EXECUTABLE} apply --reverse --check ${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/smushplay-port.patch
            WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay
            RESULT_VARIABLE SWR_SMUSH_PATCHED OUTPUT_QUIET ERROR_QUIET)
        if(NOT SWR_SMUSH_PATCHED EQUAL 0)
            execute_process(
                COMMAND ${GIT_EXECUTABLE} apply ${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/smushplay-port.patch
                WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay
                RESULT_VARIABLE SWR_SMUSH_APPLY)
            if(NOT SWR_SMUSH_APPLY EQUAL 0)
                message(FATAL_ERROR "could not apply third_party/patches/smushplay-port.patch to third_party/smushplay")
            endif()
            message(STATUS "SWR: applied smushplay-port.patch")
        endif()
    endif()
endif()

# globals.h/globals.c from data_symbols.syms
add_custom_command(
    OUTPUT
        ${CMAKE_CURRENT_BINARY_DIR}/global_touch.stamp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.c
    COMMAND ${CMAKE_COMMAND} -E touch global_touch.stamp
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/GenerateGlobalHeaderFromSymbols.py
    DEPENDS ${CMAKE_SOURCE_DIR}/data_symbols.syms
)
add_custom_target(generate_global_h ALL DEPENDS global_touch.stamp)

add_library(swe1r_globals INTERFACE)
target_include_directories(swe1r_globals INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)
if(NOT SWR_PORT)
    target_compile_definitions(swe1r_globals INTERFACE INCLUDE_DX_HEADERS=1)
endif()

file(GLOB SOURCES
    src/main.c
    src/swr.c
    src/stdPlatform.c
    src/FUN.c
    src/Dss/*c
    src/Engine/*.c
    src/General/*.c
    src/Gui/*.c
    src/Main/*.c
    src/Platform/*.c
    src/Primitives/*.c
    src/Raster/*.c
    src/Unknown/*.c
    src/Win95/*.c
    src/Swr/*.c
)
if (CMAKE_C_COMPILER_ID STREQUAL "GNU")
    # Checked bit-for-bit against retail: round x87 intermediates on assignment and cast (ISO
    # semantics) like MSVC's spills. Inexact floating literals must be written as exact hex floats.
    set_source_files_properties(
        src/General/stdMath.c
        src/Primitives/rdMath.c
        src/Primitives/rdMatrix.c
        src/Primitives/rdVector.c
        PROPERTIES COMPILE_OPTIONS -fexcess-precision=standard)
endif()

# hook_generated.c: the table that ties every body to its retail address
file(GLOB_RECURSE HOOK_HEADER_FILES RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}/src" "src/*.h")
# The 64-bit port's native side (cmake/WasmPort.cmake) is not game code.
list(FILTER HOOK_HEADER_FILES EXCLUDE REGEX "^Port/wasm/")
add_custom_command(
    OUTPUT
        ${CMAKE_CURRENT_BINARY_DIR}/generated_hooks.stamp
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/hook_generated.c
    COMMAND ${CMAKE_COMMAND} -E touch generated_hooks.stamp
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_SOURCE_DIR}/scripts/GenerateHooks.py ${SOURCES} ${HOOK_HEADER_FILES}
    DEPENDS ${SOURCES}
)
add_custom_target(generate_hooks ALL DEPENDS generated_hooks.stamp)

# Initial values written in C: src/data/*.c (standalone/tools/gen_data_c.py converts them from the EXE).
file(GLOB DATA_SOURCES src/data/*.c)

# Owned globals: every named global with bytes of its own becomes a real variable
# (standalone/tools/gen_owned_globals.py). Sizes come from the compiler, via a small program.
set(OWNED_DIR ${CMAKE_CURRENT_BINARY_DIR}/owned)
set(OWNED_SIZES_C ${OWNED_DIR}/global_sizes.c)
add_custom_command(OUTPUT ${OWNED_SIZES_C}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${OWNED_DIR}
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py sizes
            ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h ${OWNED_SIZES_C}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py
    VERBATIM)
if(ANDROID OR SWR_GUEST)
    # The target's binaries cannot run here: compile the size table for the target and read it
    # back out of the object file.
    set(OWNED_SIZES_OBJ_C ${OWNED_DIR}/global_sizes_obj.c)
    add_custom_command(OUTPUT ${OWNED_SIZES_OBJ_C}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${OWNED_DIR}
        COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py sizes-obj
                ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h ${OWNED_SIZES_OBJ_C}
        DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py
        VERBATIM)
    add_library(swr_global_sizes OBJECT ${OWNED_SIZES_OBJ_C})
else()
    add_executable(swr_global_sizes ${OWNED_SIZES_C})
endif()
add_dependencies(swr_global_sizes generate_global_h)
target_link_libraries(swr_global_sizes PRIVATE swe1r_globals)
target_include_directories(swr_global_sizes PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/generated)
if(SWR_PORT)
    target_include_directories(swr_global_sizes PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/compat)
    if(SWR_USE_SYSTEM_VULKAN_HEADERS)
        find_package(Vulkan QUIET)
        if(Vulkan_FOUND AND Vulkan_INCLUDE_DIRS)
            target_include_directories(swr_global_sizes PRIVATE ${Vulkan_INCLUDE_DIRS})
        endif()
    else()
        target_include_directories(swr_global_sizes PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan/include)
    endif()
    target_compile_options(swr_global_sizes PRIVATE ${SWR_PORT_ARCH_FLAGS})
    if(NOT ANDROID AND NOT SWR_GUEST)
        target_link_options(swr_global_sizes PRIVATE ${SWR_PORT_LINK_FLAGS})
    endif()
endif()
if(ANDROID OR SWR_GUEST)
    set(SWR_GLOBAL_SIZES_COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py sizes-from-obj
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h $<TARGET_OBJECTS:swr_global_sizes> ${OWNED_DIR}/global_sizes.txt)
else()
    set(SWR_GLOBAL_SIZES_COMMAND swr_global_sizes > ${OWNED_DIR}/global_sizes.txt)
endif()
add_custom_command(OUTPUT ${OWNED_DIR}/globals_owned.h ${OWNED_DIR}/globals_owned.c
    COMMAND ${SWR_GLOBAL_SIZES_COMMAND}
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py owned
            ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/globals.h ${OWNED_DIR}/global_sizes.txt
            ${CMAKE_CURRENT_SOURCE_DIR}/standalone/owned_extents.txt
            ${OWNED_DIR}/globals_owned.h ${OWNED_DIR}/globals_owned.c data=${CMAKE_CURRENT_SOURCE_DIR}/src/data
            $<$<BOOL:${SWR_STANDALONE_OWNED_GUARDED}>:guarded>
    DEPENDS swr_global_sizes $<$<OR:$<BOOL:${ANDROID}>,$<BOOL:${SWR_GUEST}>>:$<TARGET_OBJECTS:swr_global_sizes>> ${CMAKE_CURRENT_SOURCE_DIR}/standalone/tools/gen_owned_globals.py
            ${CMAKE_CURRENT_SOURCE_DIR}/standalone/owned_extents.txt ${DATA_SOURCES}
    VERBATIM)
add_custom_target(generate_owned_globals DEPENDS ${OWNED_DIR}/globals_owned.h ${OWNED_DIR}/globals_owned.c)
# Keeps each canary right after its block (see gen_owned_globals.py).
# clang has no -fno-toplevel-reorder; it emits a file's globals in order anyway.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set_source_files_properties(${OWNED_DIR}/globals_owned.c PROPERTIES COMPILE_OPTIONS "-fno-toplevel-reorder;-fno-common")
else()
    set_source_files_properties(${OWNED_DIR}/globals_owned.c PROPERTIES COMPILE_OPTIONS "-fno-common")
endif()

if(SWR_PORT)
    # POSIX port (Linux, Android): SDL3 window/input + fake DDraw/D3D backed by Vulkan.
    set(PORT_SOURCES ${SOURCES})
    list(REMOVE_ITEM PORT_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/stdControl.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/a3d.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/cifr.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Platform/wuRegistry.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Win95/stdComm.c
    )
    file(GLOB PORT_OWN CONFIGURE_DEPENDS src/Port/port_*.c)
    if(SWR_GUEST)
        # The wasm32 game: SDL, Vulkan, touch/gamepad input and Android start-up stay native
        # (cmake/WasmPort.cmake); src/Port/wasm/guest_*.c reach them as wasm imports.
        list(REMOVE_ITEM PORT_OWN
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_vulkan.c
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_input.c
            ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_android.c)
        file(GLOB PORT_GUEST CONFIGURE_DEPENDS src/Port/wasm/guest_*.c)
        list(APPEND PORT_OWN ${PORT_GUEST})
    endif()
    set(PORT_SMUSH
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/smush/smush_port.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/smushvideo.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/stream.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/blocky16.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/codec37.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/codec47.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/codec48.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/util.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/audioman.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/audiostream.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/rate.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/pcm.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/vima.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/smushchannel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/saudchannel.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay/imusechannel.cpp)
    if(SWR_GUEST)
        set(SWR_PORT_TARGET swe1r_guest)
        add_executable(${SWR_PORT_TARGET})
        set_target_properties(${SWR_PORT_TARGET} PROPERTIES SUFFIX ".wasm")
    elseif(ANDROID)
        # SDL's Java activity loads libSDL3.so, then libmain.so and calls its SDL_main.
        set(SWR_PORT_TARGET main)
        add_library(${SWR_PORT_TARGET} SHARED)
    else()
        set(SWR_PORT_TARGET swe1r_port)
        add_executable(${SWR_PORT_TARGET})
    endif()
    target_sources(${SWR_PORT_TARGET} PRIVATE
        ${PORT_SOURCES}
        ${PORT_OWN}
        ${PORT_SMUSH}
        ${CMAKE_CURRENT_SOURCE_DIR}/standalone/data_relocs.c
        ${DATA_SOURCES}
        ${OWNED_DIR}/globals_owned.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/hook_generated.c)
    add_dependencies(${SWR_PORT_TARGET} generate_global_h generate_hooks generate_owned_globals)
    target_include_directories(${SWR_PORT_TARGET} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/compat
        ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/smush
        ${CMAKE_CURRENT_SOURCE_DIR}/third_party/smushplay
        ${CMAKE_CURRENT_SOURCE_DIR}/standalone
        ${OWNED_DIR})
    if(SWR_USE_SYSTEM_VULKAN_HEADERS)
        find_package(Vulkan QUIET)
        if(Vulkan_FOUND AND Vulkan_INCLUDE_DIRS)
            target_include_directories(${SWR_PORT_TARGET} PRIVATE ${Vulkan_INCLUDE_DIRS})
            message(STATUS "SWR: using system Vulkan headers: ${Vulkan_INCLUDE_DIRS}")
        else()
            message(STATUS "SWR: SWR_USE_SYSTEM_VULKAN_HEADERS=ON but Vulkan package not found; relying on system include paths")
        endif()
    else()
        target_include_directories(${SWR_PORT_TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan/include)
    endif()
    target_compile_definitions(${SWR_PORT_TARGET} PRIVATE
        GLFW_INCLUDE_NONE=1 SWR_STANDALONE=1 SWR_DATA_RELOC=1 SWR_GLOBALS_OWNED=1
        _GNU_SOURCE)
    # The game was built with MSVC, which wraps signed overflow and does not optimise on type
    # aliasing; the reconstructed code relies on both (swrUtils_Rand's LCG overflows on
    # purpose). Without -fwrapv clang dropped its sign test, so random picks came out negative:
    # pilot and planet indices of -22, -2, and a crash at race start.
    target_compile_options(${SWR_PORT_TARGET} PRIVATE
        -g ${SWR_PORT_ARCH_FLAGS} -fwrapv -fno-strict-aliasing
        -Wno-multichar -Werror=incompatible-pointer-types -Werror=implicit-function-declaration)
    if(SWR_PORT_LINK_FLAGS)
        target_link_options(${SWR_PORT_TARGET} PRIVATE ${SWR_PORT_LINK_FLAGS})
    endif()

    if(SWR_GUEST)
        # SDL's headers declare what the guest calls; the native side implements those imports.
        target_include_directories(${SWR_PORT_TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL/include)
        target_compile_options(${SWR_PORT_TARGET} PRIVATE -Wno-ignored-attributes
            -Wno-error=format-security -Wno-error=incompatible-pointer-types-discards-qualifiers
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-register -fno-exceptions>)
        target_compile_definitions(${SWR_PORT_TARGET} PRIVATE _WASI_EMULATED_SIGNAL _WASI_EMULATED_MMAN
            _WASI_EMULATED_PROCESS_CLOCKS)
        target_link_options(${SWR_PORT_TARGET} PRIVATE
            # Native functions (src/Port/wasm/host_*.c) the game calls.
            "-Wl,--allow-undefined-file=${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/imports.txt"
            # The stack goes below the data, so an overflow traps. Its size also puts the game's
            # own data and heap at 24 MiB and up: anything in [SWR_DATA_LO, SWR_DATA_HI)
            # (0x4ac000-0xece000) is taken for a retail address and remapped into the data image
            # (swr_data_ptr, swrText_InitFonts, the relocation passes), so no guest pointer may
            # lie there. The stack starts at 24 MiB too and would have to pass 8.5 MiB to reach
            # it (retail used 1 MiB). guest_main.c checks the layout at start-up.
            "-Wl,-z,stack-size=25165824" "-Wl,--stack-first"
            # Guest functions the native side calls back (port_vulkan.c).
            "-Wl,--export=port_ddraw_tss_address_u" "-Wl,--export=port_ddraw_tss_address_v"
            "-Wl,--export=malloc" "-Wl,--export=free"
            -lwasi-emulated-signal -lwasi-emulated-mman -lwasi-emulated-process-clocks)
        set_property(TARGET ${SWR_PORT_TARGET} APPEND PROPERTY LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/imports.txt)
        # zlib for smushplay (compressed videos), from the third_party/zlib submodule.
        set(SWR_ZLIB ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib)
        add_library(swr_zlib STATIC ${SWR_ZLIB}/adler32.c ${SWR_ZLIB}/crc32.c ${SWR_ZLIB}/inflate.c
            ${SWR_ZLIB}/inffast.c ${SWR_ZLIB}/inftrees.c ${SWR_ZLIB}/uncompr.c ${SWR_ZLIB}/zutil.c)
        target_include_directories(swr_zlib PUBLIC ${SWR_ZLIB})
        target_compile_definitions(swr_zlib PRIVATE Z_HAVE_UNISTD_H)
        target_link_libraries(${SWR_PORT_TARGET} PRIVATE swe1r_globals swr_zlib)
    elseif(ANDROID)
        # SDL3 from the third_party/SDL submodule, as the shared library SDLActivity expects.
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
        set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
        set(SDL_TESTS OFF CACHE BOOL "" FORCE)
        set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
        add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL ${CMAKE_CURRENT_BINARY_DIR}/SDL EXCLUDE_FROM_ALL)
        # Retail's calling-convention attributes mean nothing off x86; keep clang quiet about them.
        # NDK clang makes these errors by default; retail code passes const GUIDs and translated
        # format strings as GCC builds do.
        target_compile_options(${SWR_PORT_TARGET} PRIVATE -Wno-ignored-attributes
            -Wno-error=format-security -Wno-error=incompatible-pointer-types-discards-qualifiers
            $<$<COMPILE_LANGUAGE:CXX>:-Wno-register>)
        # Vulkan, the Android log and zlib come with the platform; pthread lives in bionic's libc.
        target_link_libraries(${SWR_PORT_TARGET} PRIVATE swe1r_globals SDL3::SDL3-shared vulkan android log z m dl)
        target_link_options(${SWR_PORT_TARGET} PRIVATE "-Wl,--no-undefined")
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
        if(SWR_USE_SYSTEM_VULKAN_HEADERS)
            find_package(Vulkan QUIET)
            if(Vulkan_FOUND)
                target_link_libraries(${SWR_PORT_TARGET} PRIVATE swe1r_globals PkgConfig::SDL3 Vulkan::Vulkan m dl pthread z)
            else()
                target_link_libraries(${SWR_PORT_TARGET} PRIVATE swe1r_globals PkgConfig::SDL3 vulkan m dl pthread z)
            endif()
        else()
            target_link_libraries(${SWR_PORT_TARGET} PRIVATE swe1r_globals PkgConfig::SDL3 vulkan m dl pthread z)
        endif()
    endif()
else()
    file(GLOB STANDALONE_OWN standalone/*.c)
    add_executable(swe1r_standalone WIN32
        ${SOURCES}
        ${STANDALONE_OWN}
        ${DATA_SOURCES}
        ${OWNED_DIR}/globals_owned.c
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated/hook_generated.c)
    add_dependencies(swe1r_standalone generate_global_h generate_hooks generate_owned_globals)
    target_include_directories(swe1r_standalone PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/src/generated
        ${CMAKE_CURRENT_SOURCE_DIR}/standalone
        ${OWNED_DIR})
    target_compile_definitions(swe1r_standalone PRIVATE GLFW_INCLUDE_NONE=1 SWR_STANDALONE=1 SWR_DATA_RELOC=1 SWR_GLOBALS_OWNED=1)
    target_link_libraries(swe1r_standalone PRIVATE swe1r_globals swr_memsafety winmm Comctl32 ole32 version dxguid dinput)
    # Nothing depends on a fixed address (no retail code or data range): plain ASLR.
    target_link_options(swe1r_standalone PRIVATE "-Wl,--dynamicbase" "-Wl,--stack,0x100000" "-static")
endif()
