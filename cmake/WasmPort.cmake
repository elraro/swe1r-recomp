# The port on a 64-bit target (arm64-v8a, x86_64, 64-bit Linux): included from CMakeLists.txt
# when SWR_PORT_WASM is on.
#
# The game keeps pointers in 32-bit slots (retail's data image, the asset files it patches in
# place, the hook table), so it is not built for the 64-bit target itself:
#   1. an inner build (SWR_GUEST, wasi-sdk) compiles the game and its Win32/DirectX stand-ins
#      for wasm32 -> swe1r_guest.wasm, where pointers are 32 bits as on retail;
#   2. wasm2c (WABT) turns that module into C;
#   3. that C, the wasm2c runtime, and the native side -- SDL, Vulkan (port_vulkan.c), touch and
#      gamepad input (port_input.c), WASI files and clocks (src/Port/wasm/host_*.c) -- build the
#      target's libmain.so (Android) or swe1r_port (Linux).
#
# Tools (CMake variables or environment variables of the same name):
#   WASI_SDK_PATH  wasi-sdk (https://github.com/WebAssembly/wasi-sdk), e.g. wasi-sdk-34.0
#   WABT_PATH      WABT release holding bin/wasm2c, version matching third_party/wasm2c-rt

include(ExternalProject)

foreach(tool WASI_SDK_PATH WABT_PATH)
    if(NOT ${tool} AND DEFINED ENV{${tool}})
        set(${tool} $ENV{${tool}})
    endif()
endforeach()
if(NOT WASI_SDK_PATH OR NOT EXISTS ${WASI_SDK_PATH}/share/cmake/wasi-sdk-p1.cmake)
    message(FATAL_ERROR "64-bit port: set WASI_SDK_PATH to a wasi-sdk release (BUILD_ANDROID.md); got '${WASI_SDK_PATH}'")
endif()
find_program(SWR_WASM2C wasm2c HINTS ${WABT_PATH}/bin REQUIRED)
message(STATUS "SWR: 64-bit port via wasm32: wasi-sdk ${WASI_SDK_PATH}, ${SWR_WASM2C}")

# 1. The game as wasm32.
set(SWR_GUEST_DIR ${CMAKE_CURRENT_BINARY_DIR}/guest)
set(SWR_GUEST_WASM ${SWR_GUEST_DIR}/swe1r_guest.wasm)
set(SWR_GUEST_ARGS
    -DCMAKE_TOOLCHAIN_FILE=${WASI_SDK_PATH}/share/cmake/wasi-sdk-p1.cmake
    -DWASI_SDK_PREFIX=${WASI_SDK_PATH}
    -DCMAKE_BUILD_TYPE=Release
    -DSWR_GUEST=ON
    -DPYTHON_EXECUTABLE=${PYTHON_EXECUTABLE})
if(CMAKE_MAKE_PROGRAM)
    list(APPEND SWR_GUEST_ARGS -DCMAKE_MAKE_PROGRAM=${CMAKE_MAKE_PROGRAM})
endif()
ExternalProject_Add(swr_guest
    SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR}
    BINARY_DIR ${SWR_GUEST_DIR}
    CMAKE_ARGS ${SWR_GUEST_ARGS}
    BUILD_COMMAND ${CMAKE_COMMAND} --build . --target swe1r_guest
    BUILD_ALWAYS ON
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS ${SWR_GUEST_WASM})

# 2. wasm32 -> C. Split into parts so they compile in parallel. patch_w2c.py makes indirect calls
#    with a mismatched function type behave as in the native build instead of trapping.
set(SWR_W2C_DIR ${CMAKE_CURRENT_BINARY_DIR}/w2c)
set(SWR_W2C_PARTS 16)
set(SWR_W2C_SOURCES)
math(EXPR SWR_W2C_LAST "${SWR_W2C_PARTS} - 1")
foreach(i RANGE ${SWR_W2C_LAST})
    list(APPEND SWR_W2C_SOURCES ${SWR_W2C_DIR}/swe1r_${i}.c)
endforeach()
add_custom_command(
    OUTPUT ${SWR_W2C_SOURCES} ${SWR_W2C_DIR}/swe1r.h ${SWR_W2C_DIR}/swe1r-impl.h
    COMMAND ${CMAKE_COMMAND} -E make_directory ${SWR_W2C_DIR}
    COMMAND ${SWR_WASM2C} ${SWR_GUEST_WASM} -n swe1r --disable-tail-call --num-outputs=${SWR_W2C_PARTS}
            -o ${SWR_W2C_DIR}/swe1r.c
    COMMAND ${PYTHON_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/patch_w2c.py ${SWR_W2C_DIR}/swe1r-impl.h
    DEPENDS swr_guest ${SWR_GUEST_WASM} ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/patch_w2c.py
    COMMENT "wasm2c: swe1r_guest.wasm -> C"
    VERBATIM)
set_source_files_properties(${SWR_W2C_SOURCES} PROPERTIES
    GENERATED ON
    # Generated code: optimise it whatever the build type, and keep its debug info out.
    COMPILE_OPTIONS "-O2;-g0;-w")

# 3. The native side.
set(SWR_WASM_HOST_SOURCES
    ${SWR_W2C_SOURCES}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/wasm2c-rt/wasm-rt-impl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/wasm2c-rt/wasm-rt-mem-impl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/wasm2c-rt/wasm-rt-exceptions-impl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/host_main.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/host_sdl.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm/host_wasi.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_vulkan.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_input.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/port_android.c)

if(ANDROID)
    set(SWR_PORT_TARGET main)
    add_library(${SWR_PORT_TARGET} SHARED ${SWR_WASM_HOST_SOURCES})
else()
    set(SWR_PORT_TARGET swe1r_port)
    add_executable(${SWR_PORT_TARGET} ${SWR_WASM_HOST_SOURCES})
endif()
add_dependencies(${SWR_PORT_TARGET} swr_guest)
target_include_directories(${SWR_PORT_TARGET} PRIVATE
    ${SWR_W2C_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/wasm2c-rt
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port
    ${CMAKE_CURRENT_SOURCE_DIR}/src/Port/wasm)
if(SWR_USE_SYSTEM_VULKAN_HEADERS)
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND AND Vulkan_INCLUDE_DIRS)
        target_include_directories(${SWR_PORT_TARGET} PRIVATE ${Vulkan_INCLUDE_DIRS})
    endif()
else()
    target_include_directories(${SWR_PORT_TARGET} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/vulkan/include)
endif()
target_compile_definitions(${SWR_PORT_TARGET} PRIVATE
    _GNU_SOURCE
    # Memory accesses are checked by guard pages around the wasm memory, without a signal
    # handler: an access outside it crashes like a native one would. No call-depth counting:
    # the game thread has a large native stack (host_main.c).
    WASM_RT_MEMCHECK_GUARD_PAGES=1
    WASM_RT_SKIP_SIGNAL_RECOVERY=1
    WASM_RT_NONCONFORMING_UNCHECKED_STACK_EXHAUSTION=1)

if(ANDROID)
    set(SDL_SHARED ON CACHE BOOL "" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "" FORCE)
    set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL ${CMAKE_CURRENT_BINARY_DIR}/SDL EXCLUDE_FROM_ALL)
    target_link_libraries(${SWR_PORT_TARGET} PRIVATE SDL3::SDL3-shared vulkan android log m dl)
    target_link_options(${SWR_PORT_TARGET} PRIVATE "-Wl,--no-undefined")
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(SDL3 REQUIRED IMPORTED_TARGET sdl3)
    find_library(SWR_VULKAN_LIB NAMES vulkan libvulkan.so.1 REQUIRED)
    find_package(Threads REQUIRED)
    target_link_libraries(${SWR_PORT_TARGET} PRIVATE PkgConfig::SDL3 ${SWR_VULKAN_LIB} Threads::Threads m dl)
endif()
