# swinx 命名句柄表说明

> 适用范围：`swinx/src/sharedmem.h`、`swinx/src/platform/posix/sysobjs.cpp`（`GLobalHandleTable`）、`swinx/CMakeLists.txt`
> 日期：2026-11-26

---

## 1. 它解决什么问题

Windows 允许带名字创建或打开内核对象，例如：

```cpp
HANDLE hEvt = CreateEventA(NULL, TRUE, FALSE, "my_app_quit");
HANDLE hEvt2 = OpenEventA(EVENT_ALL_ACCESS, FALSE, "my_app_quit");
```

两个进程即使互不相识，只要名字相同就拿到指向同一个对象的句柄。POSIX 没有等价概念，swinx 用「一张全局句柄表 + 每个命名对象一个 POSIX 后端（FIFO / 共享内存段）」来模拟这套语义：

- 句柄值本身仍是进程内指针，不能跨进程传递（与 Windows 一致）；
- 跨进程可见的是"名字 → 对象"的映射，表项里的 `nRef` 记录当前有多少句柄引用它；
- 匿名对象（`name == NULL`）不占表项，只在进程内分配；
- 最后一个句柄关闭时 `nRef` 归零，表项被回收，后端 FIFO / 共享段被 unlink。

因此这张表只对**命名**对象有意义，它的存储方式决定这些对象能否被同机其它进程看到。

## 2. 表的结构

`sysobjs.cpp` 中的定义：

- `TableHeader`：`key`（表密钥）、`totalSize`（槽位数）、`used`（已用槽位）、`magic`（布局指纹，含 `sizeof(HandleData)`，用于识别并丢弃不兼容构建遗留的旧共享段）；
- `HandleData`：`type`、`nRef`、`szName[100]`（后端 FIFO / 共享段的实际路径）、`szNick[MAX_PATH + 1]`（规范化后的用户名字）、以及事件 / 信号量 / 互斥量 / 文件映射 / 定时器的参数联合体。

每槽大小约 1.1KB（`MAX_PATH = 1000`，wasm 布局实测 1152B/槽），整张表约为 `槽位数 × 每槽大小 + 表头`。

建表时机是库加载期的静态构造（`s_globalHandleTable`），所以**存储模式与槽位数都必须在编译期确定**，运行期不能切换。

创建命名对象时先按 `szNick` 查找已有表项，命中则 `nRef++` 复用；未命中则找空闲槽位写入。表满时 debug 构建会触发 `assert(index != -1)`，发布构建下会越界访问，属于未定义行为——必须按实际需要配置槽位数。

## 3. 两种存储模式

| | 进程内表（local） | 共享内存表（shared） |
| --- | --- | --- |
| 存储 | `new HandleData[N]()`，进程堆 | 命名共享内存（`shm_open` + `mmap`；移动端为 `ASharedMemory` / 临时文件，失败回退堆内存） |
| 表锁 | `std::recursive_mutex`（`LocalHandleTableLock`） | 桌面：命名 fcntl 记录锁；移动端：进程内实现 |
| 跨进程可见 | 否 | 是（同机、同用户、名字与平台前缀一致时） |
| 启动开销 | 立即分配并清零全部槽位（64 槽 ≈ 72KB） | `mmap` 惰性分页，真正访问的页才占内存 |
| 系统残留 | 无共享段、无表锁文件 | 共享段（正常退出 unlink）与锁文件（按设计保留，见《文件锁实现机制》） |
| 异常退出 | 表随进程消失，无残留 | 段可能残留；下次启动按 `magic` / `used` 校验，修复计数或丢弃重建 |
| 程序间干扰 | 无 | 同一构建内的进程共用一张表；不同构建由 `SWINX_IPC_NAMESPACE` 隔离（见 §5.2） |

需要注意：local 只改变**表**的存储。命名同步对象各自的 FIFO（`/tmp/<ns>-fifo.<slot>`）和命名文件映射的共享段仍按槽位创建，只是其它进程拿不到同一个槽位，按名字查找不会命中，因此跨进程共享不成立。

## 4. 平台默认与选择建议

`SWINX_LOCAL_HANDLE_TABLE` 的平台默认值：

| 平台 | 默认 | 原因 |
| --- | --- | --- |
| macOS | shared | 不支持通过 HWND 跨进程 `SendMessage`/`PostMessage`，但命名事件 / 互斥量 / 信号量仍可借助共享内存表跨进程同步；App Store 沙箱若禁止 `shm_open`，可显式改用 local |
| iOS | local | Apple 移动端沙箱不保证跨进程共享内存与文件锁语义 |
| wasm（Emscripten） | local | 单进程；65535 槽会在线性内存里占约 72MB |
| FreeRTOS | local | 裸机没有共享内存与文件锁 |
| Linux 桌面 | shared | 需要保留 `CreateEvent/OpenEvent` 等跨进程语义 |
| Android / OHOS | local | App 按单进程使用；沙箱内共享内存/文件锁路径不可靠，进程内表也避免多进程组件之间互相命中同名对象 |

选择建议：

- 单进程应用、移动 App（Android / OHOS / iOS）、浏览器（wasm）、裸机 → local；
- 同一台机器上多个进程需要通过命名事件 / 互斥量 / 信号量 / 文件映射协作（典型如 `components/SIpcObject`）→ macOS 与 Linux 桌面保持 shared；
- 移动端（iOS / Android / OHOS）默认不提供跨进程共享，确需跨进程通信应改用 socket / XPC / Binder 等平台机制；macOS 不支持通过 HWND 跨进程发消息，但命名同步对象可以跨进程使用。

## 5. 配置方法

### 5.1 SWINX_LOCAL_HANDLE_TABLE

`swinx/CMakeLists.txt` 中的布尔选项，默认值按 §4 的平台规则计算，可显式覆盖：

```bash
# 单进程应用（macOS / Linux 桌面）改用进程内表，减少共享段与锁文件
cmake -S . -B build -DSWINX_LOCAL_HANDLE_TABLE=ON
```

选项最终变成 `-DSWINX_LOCAL_HANDLE_TABLE=0/1`，并以 **PUBLIC** 方式挂在 `swinx` 目标上，使测试和下游目标看到与库一致的取值（`fun_test` 据此跳过错进程用例）。

不使用 swinx CMake 的自定义构建（如直接编译源码的第三方工程）可以不传该宏，`sharedmem.h` 会按 `__EMSCRIPTEN__ || SFR_PLATFORM || __IOS__ || __ANDROID__ || __OHOS__` 兜底为 1，其余为 0（macOS 兜底为共享内存表）。

### 5.2 SWINX_IPC_NAMESPACE

控制共享内存段、命名同步对象 FIFO、命名文件映射段和 fcntl 锁文件的**名字命名空间**。默认留空：首次 configure 时生成随机标识并写入缓存（形如 `soui-1a2b3c4d5e6f`），因此**同一份构建产生的进程可以互相看到命名对象，另一次独立构建（换机器、换目录、重新配置）不会命中同一批名字**。

```bash
# 让主程序与单独编译的插件共享命名对象：显式指定同一个命名空间
cmake -S . -B build_app   -DSWINX_IPC_NAMESPACE=myapp
cmake -S . -B build_plug  -DSWINX_IPC_NAMESPACE=myapp

# 换一个命名空间即可让两套程序完全隔离
cmake -S . -B build_b -DSWINX_IPC_NAMESPACE=myapp-b
```

约束与细节：

- 只允许字母、数字、`_`、`.`、`-`，长度不超过 48（句柄表内的名字段是定长缓冲区）；
- 同一构建目录重复 configure 会沿用缓存值，只有删除构建目录或显式改值才会变化；
- 派生的名字示例：共享段 `/<ns>-gtable`、命名文件映射 `/<ns>-filemap.<slot>`、FIFO `/tmp/<ns>-fifo.<slot>`、锁文件 `/tmp/<ns>-flock-<name>.lock`；
- 非 CMake 构建未注入该宏时，`sharedmem.h` 兜底为 `"soui"`（即所有此类构建共用同一批名字）；
- 更换命名空间后，旧命名空间遗留的共享段 / FIFO 不会被自动清理，需要时手工删除（Linux 下 `/dev/shm/<ns>-*`，文件名含 `<ns>`）。

### 5.3 SWINX_HANDLE_TABLE_SIZE

槽位数，留空表示使用平台默认值（进程内表 64，共享内存表 65535）：

```bash
# 单进程应用需要更多命名对象时调大，例如 1024 槽
cmake -S . -B build -DSWINX_HANDLE_TABLE_SIZE=1024
```

内存估算（以 wasm 布局 1152B/槽 计）：

| 槽位数 | 约占用 |
| --- | --- |
| 64（local 默认） | 72KB |
| 1024 | 1.1MB |
| 65535（shared 默认） | 72MB |

64 槽限制的是**同时存在的命名对象总数**（事件、互斥量、信号量、文件映射、定时器合计）；匿名对象不占槽位。

### 5.4 确认当前构建的取值

```bash
grep -E '^SWINX_LOCAL_HANDLE_TABLE|^SWINX_HANDLE_TABLE_SIZE|^SWINX_IPC_NAMESPACE' build/CMakeCache.txt
ninja -C build -t commands swinx | grep -o 'SWINX_LOCAL_HANDLE_TABLE=[01]' | sort -u
ninja -C build -t commands swinx | grep -o 'SWINX_IPC_NAMESPACE=\\"[^"]*\\"' | sort -u
```

## 6. 行为影响与注意事项

- **跨进程的 `OpenXxx` 在 local 模式下不再成立**：另一个进程创建的命名对象在本进程内不可见，`OpenEventA` 等会返回失败（与 Windows 上"名字不存在"的表现一致）。
- **`components/SIpcObject` 在 iOS / Android / OHOS 上不可用**：这些平台默认使用进程内表；macOS 默认恢复共享内存表后命名对象可跨进程，但组件内依赖 HWND / 窗口消息的部分在 macOS 上仍不可用。
- **回归用例会按构建配置跳过**：`demos/fun_test/test_flock.cpp` 中 `named_objects_usable_after_abrupt_exit` 与 `startup_survives_crashed_lock_holder` 验证跨进程语义，local 构建下按成功跳过；`crash_holder_releases_flock` 与 `startup_probe` 仍会执行。
- **句柄不可跨进程传递**：即使 shared 模式，`HANDLE` 值也只在创建它的进程内有效，与 Windows 的 `DuplicateHandle` 行为需另行实现。
- **模式切换不迁移数据**：local ↔ shared 只影响后续运行，原来残留的共享段不会自动导入；shared 模式下布局不兼容的旧段会被 `magic` 检测并重建。
- **local 模式启动即分配整表**：64 槽约 72KB 一次性清零，建表过程不再访问文件系统；shared 模式依赖惰性分页，但首次建段需要文件系统权限。
- **跨构建默认隔离**：`SWINX_IPC_NAMESPACE` 为每次独立配置生成随机标识，同一个 App 的多份旧版本、同机不同开发者的构建不会争用同一段共享内存或同名 FIFO；需要跨构建互通时必须显式指定相同命名空间。

## 7. 验证方法

```bash
# 1. 构建并确认宏取值（iOS / Android / OHOS / wasm / FreeRTOS 为 1，macOS / Linux 桌面为 0）
ninja -C build swinx
ninja -C build -t commands swinx | grep -o 'SWINX_LOCAL_HANDLE_TABLE=[01]' | sort -u
ninja -C build -t commands swinx | grep -o 'SWINX_IPC_NAMESPACE=[^ ]*' | sort -u

# 2. 跑句柄相关回归；local 构建下该套件 4 条用例全部通过，其中 2 条跨进程用例跳过
./build/bin/fun_test --gtest_filter='swinx_flock.*'

# 3. 观察系统残留：local 模式不应出现共享段
ls /dev/shm | grep -i soui    # Linux shared 模式下可见（POSIX shm，名字含命名空间与槽位）
ls /tmp | grep -i soui        # 锁文件与命名同步对象 FIFO，名字含命名空间
```

## 8. 相关代码与文档

- 表实现：`swinx/src/platform/posix/sysobjs.cpp`（`HandleData`、`TableHeader`、`GLobalHandleTable`、`LocalHandleTableLock`）
- 共享内存与锁：`swinx/src/sharedmem.h`、`swinx/src/platform/posix/sharedmem.cpp`
- 构建配置：`swinx/CMakeLists.txt`（`SWINX_LOCAL_HANDLE_TABLE`、`SWINX_HANDLE_TABLE_SIZE`、`SWINX_IPC_NAMESPACE`）
- 回归用例：`demos/fun_test/test_flock.cpp`
- 延伸阅读：《跨平台 Windows 内核对象实现机制》§5.1、《文件锁实现机制》
