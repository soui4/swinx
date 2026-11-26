cmake_minimum_required(VERSION 3.16)

project(swinx)
set(CMAKE_CXX_STANDARD 11)

add_compile_options(-Wno-deprecated-declarations)
add_compile_options(-Wno-unused-result)

# thirdparty（cairo / fontconfig）用 try_run 探测 __attribute__((constructor)) /
# ((destructor)) 支持度。交叉编译时 try_run 生成的程序跑不起来，配置会直接报
# "try_run() invoked in cross-compiling mode"，除非把结果固化进 cache —— 下游
# （soui-android-lib / cnchess）一直是这么做的，swinx 单独交叉编译时也必须补上。
if(CMAKE_CROSSCOMPILING)
    set(TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR_EXITCODE "0" CACHE STRING "cross-compiling: assume supported" FORCE)
    set(TOOLCHAIN_SUPPORTS_ATTRIBUTE_CONSTRUCTOR_EXITCODE__TRYRUN_OUTPUT "" CACHE STRING "" FORCE)
    set(TOOLCHAIN_SUPPORTS_ATTRIBUTE_DESTRUCTOR_EXITCODE "0" CACHE STRING "cross-compiling: assume supported" FORCE)
    set(TOOLCHAIN_SUPPORTS_ATTRIBUTE_DESTRUCTOR_EXITCODE__TRYRUN_OUTPUT "" CACHE STRING "" FORCE)
endif()

# Emscripten 下 cairo 的 CHECK_TYPE_SIZE("uint64_t" SIZEOF_UINT64_T) 走 try_run，
# 探测结果落空（cache 里 SIZEOF_UINT64_T 为空），于是 Configure_config.cmake 的
# `if(SIZEOF_UINT64_T) set(HAVE_UINT64_T 1)` 不执行；此时 cairo 继承的是上游
# fontconfig 用 check_type_size("uint64_t" UINT64_T) 写进同一 cache 的伴生变量
# HAVE_UINT64_T=TRUE，config.h 里就生成 `#define HAVE_UINT64_T TRUE`。预处理把
# 未定义的 TRUE 当 0，cairo 于是选中"两个 32 位拼 64 位"的 wideint 分支，而
# cairo-fixed-private.h 等仍按原生 int64_t 传参，交叉编译直接报 19 个类型错误。
# 这里把尺寸固化进 cache（uint64_t 存在即为 8 字节），只在 Emscripten 下生效，
# 其他平台的探测结果不变。
if(EMSCRIPTEN)
    set(SIZEOF_UINT64_T "8" CACHE INTERNAL "emscripten: try_run cannot measure uint64_t" FORCE)
endif()

if(CMAKE_SYSTEM_NAME MATCHES "Linux")
    # Linux 窗口系统后端：x11（默认）| wayland。
    # 根工程可在 add_subdirectory(swinx) 之前用任一方式覆盖，无需再维护第二个开关：
    #   -DSOUI_LINUX_BACKEND=wayland
    #   -DSOUI_USE_WAYLAND=ON
    # 也可以直接传 -DSWINX_LINUX_BACKEND=wayland。
    # 只在走 linux.cmake 时生效（freertos/wasm/mobile/macOS 分支忽略该变量）。
    # 该开关是后端选择的单一事实源：linux.cmake 据此决定参与编译的源文件目录、
    # 依赖库和导出宏（SWINX_USE_X11 / SWINX_USE_WAYLAND），两个后端不会同时编译。
    # 必须在 add_subdirectory(thirdparty) 之前解析：cairo 的 Configure_features.cmake
    # 需要据此关闭 Xlib/XCB surface，避免 Wayland 构建仍然依赖 xcb 头文件与 libxcb。
    option(SOUI_USE_WAYLAND "在 Linux 上使用原生 Wayland 后端（默认 x11）" OFF)

    # 每次配置都重新推导，避免切换后端后被上一次的缓存值粘住。
    # 优先级：显式 SOUI_LINUX_BACKEND > SOUI_USE_WAYLAND > 命令行 SWINX_LINUX_BACKEND > 默认 x11。
    if(DEFINED SOUI_LINUX_BACKEND AND NOT "${SOUI_LINUX_BACKEND}" STREQUAL "")
        set(_swinx_linux_backend "${SOUI_LINUX_BACKEND}")
    elseif(SOUI_USE_WAYLAND)
        set(_swinx_linux_backend "wayland")
    elseif(DEFINED SWINX_LINUX_BACKEND AND NOT "${SWINX_LINUX_BACKEND}" STREQUAL "")
        set(_swinx_linux_backend "${SWINX_LINUX_BACKEND}")
    else()
        set(_swinx_linux_backend "x11")
    endif()
    set(SWINX_LINUX_BACKEND "${_swinx_linux_backend}")
    if(NOT "${SWINX_LINUX_BACKEND}" MATCHES "^(x11|wayland)$")
        message(FATAL_ERROR "SWINX_LINUX_BACKEND 必须是 'x11' 或 'wayland'（当前为 '${SWINX_LINUX_BACKEND}'）")
    endif()
    message(STATUS "SWINX_LINUX_BACKEND=${SWINX_LINUX_BACKEND}")
endif()

add_subdirectory(thirdparty)

if(SOUI_ENABLE_ACC)
    add_definitions(-DSOUI_ENABLE_ACC)
endif()

# Explicit platform override. Empty => auto-select by CMAKE_SYSTEM_NAME (unchanged
# Linux/macOS/OHOS/Android/iOS behaviour). Set to "freertos" to build the swinx
# FreeRTOS port: a Linux-host compile test driven by the FreeRTOS STL-compat
# layer in src/platform/freertos/stl/ (no uSTL; only the missing concurrency primitives
# are wrapped with FreeRTOS/pthread-backed std:: types). Set to "wasm" to build the
# WebAssembly port (Emscripten): src/platform/wasm/ + the POSIX system-API layer and
# the cairo software GDI backend, producing a static libswinx.a that a JS host pumps.
set(SOUI_PLATFORM "" CACHE STRING "swinx platform override: linux|freertos|wasm (empty = auto)")
message(STATUS "SOUI_PLATFORM=${SOUI_PLATFORM} (empty = auto-select by CMAKE_SYSTEM_NAME)")

if(SOUI_PLATFORM STREQUAL "freertos")
include(freeRTOS.cmake)
elseif(SOUI_PLATFORM STREQUAL "wasm")
include(wasm.cmake)
elseif(CMAKE_SYSTEM_NAME MATCHES "OHOS|OpenHarmony|HarmonyOS|Android")
include(mobile.cmake)
elseif(CMAKE_SYSTEM_NAME MATCHES "iOS")
include(ios.cmake)
elseif(CMAKE_SYSTEM_NAME MATCHES Darwin)
include(macos.cmake)
elseif(EMSCRIPTEN)
# Emscripten must not fall through to linux.cmake: that branch globs the X11 /
# DBus / xkbcommon / ALSA stack, none of which exists in a browser.
include(wasm.cmake)
else()
include(linux.cmake)
endif()

# ---- 全局句柄表：进程内表 vs 共享内存表 --------------------------------------
# 置 ON 时 GLobalHandleTable 使用进程内堆表，不再创建命名共享内存/锁文件，
# 也不会与同机其它程序的命名对象相互干扰；置 OFF 时通过共享内存表提供跨进程
# 共享语义（CreateEvent/CreateMutex/CreateSemaphore/CreateFileMapping）。
#
# 默认按平台选择：wasm / FreeRTOS 是单进程平台；iOS / Android / OHOS 的沙箱不
# 提供可用的跨进程共享内存与文件锁语义，直接使用进程内表。macOS 虽然不支持
# 通过 HWND 跨进程 SendMessage/PostMessage，但命名事件/互斥量/信号量仍可借助
# 共享内存句柄表跨进程同步，因此 macOS 与桌面 Linux 一样默认使用共享内存表。
# 其它平台默认 OFF，可按需显式开启：
#   -DSWINX_LOCAL_HANDLE_TABLE=ON
set(_swinx_local_handle_default OFF)
if(EMSCRIPTEN OR SOUI_PLATFORM MATCHES "wasm|freertos"
   OR CMAKE_SYSTEM_NAME MATCHES "OHOS|OpenHarmony|HarmonyOS|Android|iOS")
    set(_swinx_local_handle_default ON)
endif()
option(SWINX_LOCAL_HANDLE_TABLE
    "swinx 全局句柄表使用进程内表（不通过共享内存跨进程共享）"
    ${_swinx_local_handle_default})
if(SWINX_LOCAL_HANDLE_TABLE)
    target_compile_definitions(swinx PUBLIC SWINX_LOCAL_HANDLE_TABLE=1)
else()
    target_compile_definitions(swinx PUBLIC SWINX_LOCAL_HANDLE_TABLE=0)
endif()
message(STATUS "SWINX_LOCAL_HANDLE_TABLE=${SWINX_LOCAL_HANDLE_TABLE}")

# ---- 命名 IPC 资源命名空间 ----------------------------------------------------
# 全局句柄表的共享内存段、命名同步对象的 FIFO、命名文件映射段以及 fcntl 锁文件
# 都由这一命名空间派生：同一份构建产生的多个进程共享同一批名字，另一次独立构建
# （换机器、换目录、重新 configure）不会命中同一批名字，避免不同开发者 / 不同
# 版本的 soui 互相干扰，也避免同一台机器上的新旧版本争用同一段共享内存。
#
# 留空时在首次 configure 生成随机标识并写入缓存，同一构建目录重复 configure 保持
# 不变；显式指定可让多份构建互通（例如主程序与单独编译的插件需要共享命名对象）：
#   -DSWINX_IPC_NAMESPACE=myapp
set(SWINX_IPC_NAMESPACE "" CACHE STRING
    "swinx 命名 IPC 资源命名空间（留空 = 配置时生成随机标识，不同构建互不共享）")
if("${SWINX_IPC_NAMESPACE}" STREQUAL "")
    string(RANDOM LENGTH 12 ALPHABET "0123456789abcdef" _swinx_ipc_ns_rand)
    set(SWINX_IPC_NAMESPACE "soui-${_swinx_ipc_ns_rand}" CACHE STRING
        "swinx 命名 IPC 资源命名空间（留空 = 配置时生成随机标识，不同构建互不共享）" FORCE)
endif()
if(NOT "${SWINX_IPC_NAMESPACE}" MATCHES "^[A-Za-z0-9_.-]+$")
    message(FATAL_ERROR
        "SWINX_IPC_NAMESPACE 只能包含字母、数字、'_'、'.'、'-'，当前值：${SWINX_IPC_NAMESPACE}")
endif()
string(LENGTH "${SWINX_IPC_NAMESPACE}" _swinx_ipc_ns_len)
if(_swinx_ipc_ns_len GREATER 48)
    message(FATAL_ERROR
        "SWINX_IPC_NAMESPACE 长度不能超过 48（句柄表内的 FIFO / 共享段名字段为定长缓冲区），当前长度：${_swinx_ipc_ns_len}")
endif()
target_compile_definitions(swinx PUBLIC "SWINX_IPC_NAMESPACE=\"${SWINX_IPC_NAMESPACE}\"")
message(STATUS "SWINX_IPC_NAMESPACE=${SWINX_IPC_NAMESPACE}")

# ---- 全局句柄表槽位数（可选覆盖） ------------------------------------------
# swinx 的全局句柄表（src/platform/posix/sysobjs.cpp 的 GLobalHandleTable）在源码里
# 有两个平台默认值：进程内表（wasm / FreeRTOS / iOS / Android / OHOS）64 槽，共享内存表
# （macOS / 桌面 Linux）65535 槽（见 src/sharedmem.h 的 SWINX_HANDLE_TABLE_SIZE）。
# 这里给出构建期覆盖入口：
#
#   -DSWINX_HANDLE_TABLE_SIZE=2048
#
# 该数字直接等于一块内存：wasm 下每槽 sizeof(HandleData) = 1152B，64 槽约 72KB、
# 65535 槽约 72MB（这就是 wasm-demo 之前凭空多占的内存）。不传时完全不定义该宏，
# 走源码里的内置默认值。
set(SWINX_HANDLE_TABLE_SIZE "" CACHE STRING
    "swinx 全局句柄表槽位数（留空 = 平台默认：进程内表 64，共享内存表 65535）")
if(NOT "${SWINX_HANDLE_TABLE_SIZE}" STREQUAL "")
    if(NOT "${SWINX_HANDLE_TABLE_SIZE}" MATCHES "^[1-9][0-9]*$")
        message(FATAL_ERROR
            "SWINX_HANDLE_TABLE_SIZE 必须是正整数（当前为 '${SWINX_HANDLE_TABLE_SIZE}'）")
    endif()
    target_compile_definitions(swinx PRIVATE SWINX_HANDLE_TABLE_SIZE=${SWINX_HANDLE_TABLE_SIZE})
    message(STATUS "SWINX_HANDLE_TABLE_SIZE=${SWINX_HANDLE_TABLE_SIZE} (覆盖平台默认值)")
endif()

if(SOUI_ENABLE_CORE_LIB)
	target_compile_options(swinx PRIVATE -fPIC)
endif()

# Stricter warnings for the swinx module itself (PRIVATE scope keeps
# thirdparty unaffected). GCC/Clang only; swinx is not built with MSVC.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(swinx PRIVATE -Wall -Wextra)
endif()
set_target_properties (swinx PROPERTIES
    FOLDER swinx
)

set(SOUI_SWINX swinx CACHE INTERNAL "swinx_lib")

install(TARGETS swinx
    CONFIGURATIONS Release
    RUNTIME DESTINATION bin/Release
    LIBRARY DESTINATION lib/Release
    ARCHIVE DESTINATION lib/Release
)


install(TARGETS swinx
    CONFIGURATIONS Debug
    RUNTIME DESTINATION bin/Debug
    LIBRARY DESTINATION lib/Debug
    ARCHIVE DESTINATION lib/Debug
)

install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/include" DESTINATION include/swinx)



