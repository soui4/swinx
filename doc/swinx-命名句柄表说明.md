# swinx 命名句柄表说明

> 适用范围：`swinx/src/sharedmem.h`、`swinx/src/platform/posix/sysobjs.cpp`（`GLobalHandleTable`）、`swinx/CMakeLists.txt`
> 日期：2026-12-11

---

## 1. 它解决什么问题

Windows 允许带名字创建或打开内核对象，例如：

```cpp
HANDLE hEvt = CreateEventA(NULL, TRUE, FALSE, "my_app_quit");
HANDLE hEvt2 = OpenEventA(EVENT_ALL_ACCESS, FALSE, "my_app_quit");
```

两个进程即使互不相识，只要名字相同就拿到指向同一个对象的句柄。POSIX 没有等价概念，swinx 用「一张句柄表 + 每个命名对象一个信号通道」来模拟这套语义，具体后端由构建模式决定：

- **shared**（macOS / 桌面 Linux 默认）：命名共享内存表 + 每个表项一个 `/tmp/<ns>-fifo.<slot>` FIFO，提供真正的跨进程命名对象；
- **local**（移动端 / wasm / FreeRTOS 默认，或显式 `-DSWINX_LOCAL_HANDLE_TABLE=ON`）：进程内堆表 + 每个表项一对 `pipe()` 匿名管道，只模拟进程内的命名对象语义。

两种模式共有的规则：

- 句柄值本身仍是进程内指针，不能跨进程传递（与 Windows 一致）；
- 表项里的 `nRef` 记录当前有多少句柄引用它，最后一个句柄关闭时才回收表项；
- 匿名对象（`name == NULL`）不占表项，只在进程内分配；
- 查找逻辑相同：按 `szNick` 扫描槽位，命中则复用并 `nRef++`，未命中则分配空闲槽。

因此这张表只对**命名**对象有意义。它的存储方式决定对象能否被同机其它进程看到；信号通道的实现则决定"同名对象的多个句柄"之间如何传递信号——两件事在 local 模式下**同时**改为进程内实现，详见 §3.2。

## 2. 表的结构

`sysobjs.cpp` 中的定义：

- `TableHeader`：`key`（表密钥）、`totalSize`（槽位数）、`used`（已用槽位）、`magic`（布局指纹，含 `sizeof(HandleData)` 与 `kTableLayoutVersion` 代数，用于识别并丢弃不兼容构建遗留的旧共享段）；
- `HandleData`：`type`、`nRef`、`szName[100]`（shared 下为 FIFO 路径；local 下命名同步对象不用它）、`szNick[MAX_PATH + 1]`（规范化后的用户名字）、以及事件 / 信号量 / 互斥量 / 文件映射 / 定时器的参数联合体；local 构建额外带 `pipeFd[2]`（槽位持有的匿名管道，见 §3.2）。

`kTableLayoutVersion` 现在到 **3**（1 = 初始布局，2 = `MutexData` 加递归计数，3 = `MutexData` 加 `pid_owner` / `owner_liveness`，支撑 `WAIT_ABANDONED`）。它必须跟着字段**语义**走而不是只跟 `sizeof` 走：槽位总大小由 `szNick[MAX_PATH + 1]` 决定，联合体变大通常不改变 `sizeof(HandleData)`，只靠 `sizeof` 的指纹抓不到"同尺寸、不同语义"的旧段 —— 那样旧段里的 4 字节 `MutexData` 会被当成新布局读。

每槽大小约 1.1KB（`MAX_PATH = 1000`，wasm 布局实测 1152B/槽），整张表约为 `槽位数 × 每槽大小 + 表头`。

建表时机是库加载期的静态构造（`s_globalHandleTable`），所以**存储模式与槽位数都必须在编译期确定**，运行期不能切换。

创建命名对象时先按 `szNick` 查找已有表项，命中则 `nRef++` 复用；未命中则找空闲槽位写入。表满时 debug 构建会触发 `assert(index != -1)`，发布构建下会越界访问，属于未定义行为——必须按实际需要配置槽位数。

## 3. 两种存储模式

| | 进程内表（local） | 共享内存表（shared） |
| --- | --- | --- |
| 表存储 | `new HandleData[N]()`，进程堆 | 命名共享内存（`shm_open` + `mmap`；移动端为 `ASharedMemory` / 临时文件，失败回退堆内存） |
| 表锁 | `std::recursive_mutex`（`LocalHandleTableLock`） | 桌面：命名 fcntl 记录锁；移动端：进程内实现 |
| 命名同步对象信号通道 | 每槽一对 `pipe()` 匿名管道，无路径名 | 每槽一个 `/tmp/<ns>-fifo.<slot>` FIFO 文件 |
| 命名对象内部锁 | 每槽一把 `std::recursive_mutex`（进程内，无文件） | 每个 handle 一条 fcntl 记录锁：`/tmp/<ns>-flock-key-<key>.lock` |
| 跨进程可见 | 否 | 是（同机、同用户、名字与平台前缀一致时） |
| 启动开销 | 立即分配并清零全部槽位（64 槽 ≈ 72KB）+ 64 把槽位锁 | `mmap` 惰性分页，真正访问的页才占内存 |
| 系统残留 | 无共享段、无表锁文件、无 FIFO、无对象锁文件（见 §3.2(2′)） | 共享段（正常退出 unlink）与锁文件（按设计保留，见《文件锁实现机制》） |
| 异常退出 | 表与管道随进程消失，无需清理 | 段和 FIFO 可能残留；下次启动按 `magic` / `used` 校验，修复计数或丢弃重建 |
| 程序间干扰 | 无（无同名 IPC 资源可命中） | 同一构建内的进程共用一张表；不同构建由 `SWINX_IPC_NAMESPACE` 隔离（见 §5.2） |

### 3.1 shared 模式简述

共享内存表 + FIFO 是完整的 Windows 风格跨进程实现：不同进程按同一命名空间映射同一张表，按 `szNick` 命中同一槽位，再打开同一个 FIFO 读写信号。最后一个句柄关闭时 `nRef` 归零，unlink FIFO 并回收槽位。

### 3.2 local 模式设计（进程内表 + 匿名管道）

`-DSWINX_LOCAL_HANDLE_TABLE=ON` 时，**表、信号通道和命名对象的内部锁同时切到进程内实现**，目标是在单进程应用中保留 Windows 风格的命名对象语法，同时不产生供跨进程共享命名对象用的 IPC 资源（命名文件映射的共享段仍按各自规则创建，但不再服务于跨进程对象查找，见 §3.2(5)）。

**(1) 表：堆上的定长数组**

- 静态对象 `s_globalHandleTable` 在库加载期构造：`new HandleData[N]()` 一次清零，逐槽把 `pipeFd[0]` / `pipeFd[1]` 置 `-1`，再为每槽分配一把 `std::recursive_mutex`（见 (2′)）；不创建共享段与表锁文件，也不读写表数据文件；
- `TableHeader` 是对象内的普通成员（不是 mmap 出来的），`magic` 仍包含 `sizeof(HandleData)`，用于和 shared 布局区分；
- 表锁 `LocalHandleTableLock` 是 `std::recursive_mutex`，读写共用一把锁——临界区都很短，且历史上 wasm 走 fcntl 时存在嵌套取锁路径，不可重入锁会把原来的"静默通过"变成死锁；
- 分配 / 查找逻辑与 shared 完全一致：按 `szNick` 扫描，`nRef++` 复用或取空闲槽。

**(2) 信号通道：按槽位的匿名管道**

命名事件、互斥量、信号量、定时器共用 `NamedWaitbleObj`。local 分支不创建 FIFO，而是按槽位建一对 `pipe()`：

```cpp
struct HandleData {
    // ... type / nRef / szName / szNick / data
#if SWINX_LOCAL_HANDLE_TABLE
    int pipeFd[2];   // -1 表示该槽位尚未创建管道
#endif
};

bool NamedWaitbleObj::init2(int idx)
{
    HandleData *pData = s_globalHandleTable.getHandleData(idx);
    if (pData->pipeFd[0] == -1)
        pipe(pData->pipeFd);       // 每个槽位只建一次
    pipeFd = pData->pipeFd;        // Create/Open 出的 handle 指向同一对 fd
    ++pData->nRef;
    // ...
}

int getReadFd()  { return pipeFd ? pipeFd[0] : -1; }
int getWriteFd() { return pipeFd ? pipeFd[1] : -1; }
```

等待与通知语义不变：`SetEvent` / `ReleaseSemaphore` / `ReleaseMutex` 往写端写一个字节，`WaitForSingleObject` 用 `select` 盯读端并把字节读掉。`_SynHandle` 之上的逻辑对两种后端透明，因此 §6 的等待机制同时适用于 local 与 shared。

**(2′) 命名对象的内部锁：每槽一把进程内互斥量**

命名对象的 `GlobalMutex`（`NamedWaitbleObj` / `FileMapObject` 的 `mutex` 成员）保护的是槽位里的 `sigCount`、`tid_owner` 这类共享状态，必须满足两个条件：同一槽位的多个 handle 互斥、不产生文件。local 分支因此不再走 `TSemRwLock<1>` 的 fcntl 记录锁，而是绑定表里每槽一把的 `std::recursive_mutex`：

```cpp
class GLobalHandleTable {
    std::recursive_mutex *m_slotLocks;   // new std::recursive_mutex[N]
    std::recursive_mutex *getSlotLock(int idx);
};

struct GlobalMutex {                    // local 版
    std::recursive_mutex *m_mutex;
    void init(std::recursive_mutex *m) { m_mutex = m; }
    void lock()   { if (m_mutex) m_mutex->lock(); }
    void unlock() { if (m_mutex) m_mutex->unlock(); }
};

// 三个调用点统一走这一行，具体绑什么由构建期决定
inline void initNamedObjectLock(GlobalMutex &mutex, int idx)
{
#if SWINX_LOCAL_HANDLE_TABLE
    mutex.init(s_globalHandleTable.getSlotLock(idx));
#else
    mutex.init(s_globalHandleTable.getHeader()->key + idx + 10000);
#endif
}
```

两个要点：

- 槽位锁**不能**放在 `HandleData` 里：`HandleData` 保持 POD 才能让 `new HandleData[N]()` 的 value-init 直接得到 `type == HUnknown`，把 `std::recursive_mutex` 塞进去会让整个结构变成非平凡类型。锁放在表对象上，槽位被回收再分配时复用同一把锁，语义上正好对应"这个槽位的共享状态由谁保护"。
- 互斥语义**没有缩水**，只是换了实现：fcntl 记录锁是进程级的（同进程内对同一路径重复加锁静默成功），但 shared 侧在 `TSemRwLock` 外面套了 `FlockGateState`（每锁文件一份进程内 gate 互斥量 + `holders` 计数，见 `src/sharedmem.h` 顶部说明），线程间互斥由那一层保证。local 改成槽位 `std::recursive_mutex` 是同一语义换本地原语：少一个锁文件、少一次 `open` + `fcntl`，也不再依赖 `/tmp` 可写。实测两种构建下 4 线程各 500 次 `ReleaseSemaphore` 都是 2000/2000 计数守恒、`lpPreviousCount` 无重复；而只用裸 fcntl 的对照程序 20000 次里丢了 9 次更新。

**(3) 生命周期：fd 属于槽位，不属于单个 handle**

- `CreateXxx` 首次分配槽位时建管道，`nRef = 1`；同进程 `OpenXxx` 命中同一槽位时只 `nRef++`，新 handle 的 `pipeFd` 指向**同一对 fd**——否则本进程内 `SetEvent` 的信号传不到另一个 handle；
- `NamedWaitbleObj` 析构时在表锁内 `nRef--`，**只有最后一个引用释放**才 `close` 两个 fd、把 `pipeFd` 复位为 `-1`、清 `type` 并 `used--`；提前关闭任何一个 handle 都不会切断其它 handle 的信号通道；
- 槽位被回收后再次分配会重新 `pipe()`，不会复用已关闭的 fd；
- 进程异常退出时 fd 由内核回收，没有需要 `unlink` 的路径。

**(4) 为什么 local 模式不用 FIFO**

旧实现里 local 模式也按槽位创建 `/tmp/<ns>-fifo.<slot>`。因为表按进程隔离，每个进程都从槽位 0 开始分配，两个毫无关系的进程用**完全不同的对象名**却会打开同一个 FIFO：一个进程 `SetEvent` 写入的字节会被另一个进程的 `WaitForSingleObject` 读到（误唤醒）；任一进程 `CloseHandle` 还会 unlink 另一个进程正在使用的 FIFO 路径。实测中独立进程的 verifier 因此把 `WAIT_TIMEOUT(258)` 错当成 `WAIT_OBJECT_0(0)`。匿名管道没有路径名，天然按进程隔离，从根源上消除了这两类串扰。

**(5) 边界与使用限制**

- 跨进程 `OpenEventA` / `OpenMutexA` 等一律失败（对象在本进程表中不存在），`HANDLE` 值仍只在本进程有效；
- 命名文件映射的共享段仍按 `/<ns>-filemap.<slot>` 创建，但其它进程查不到本进程的表，因此 local 下不构成跨进程共享机制；
- `fork` 出的子进程会继承父进程的 fd 与表副本，这是 fork 语义，不应把 local 命名对象当作进程间同步原语；
- **没有锁文件**：句柄表的 fcntl 锁文件与命名对象的 fcntl 记录锁都不再产生（对象锁换成槽位互斥量，见 (2′)）。local 构建在 `/tmp` 下不留下任何以命名空间为前缀的文件；移动端同样如此（那里本来就走进程内实现）；
- `SWINX_IPC_NAMESPACE` 在 local 模式下只影响命名文件映射段的名字，不再影响句柄表、同步对象的信号通道与对象锁。

## 4. 平台默认与选择建议

`SWINX_LOCAL_HANDLE_TABLE` 的平台默认值：

| 平台 | 默认 | 原因 |
| --- | --- | --- |
| macOS | shared | 不支持通过 HWND 跨进程 `SendMessage`/`PostMessage`，但命名事件 / 互斥量 / 信号量仍可借助共享内存表跨进程同步；App Store 沙箱若禁止 `shm_open`，可显式改用 local |
| iOS | local | Apple 移动端沙箱不保证跨进程共享内存与文件锁语义 |
| wasm（Emscripten） | local | 单进程；句柄表直接占线性内存，旧默认 65535 槽曾占约 72MB，现默认 64 槽约 72KB |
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

选项最终变成 `-DSWINX_LOCAL_HANDLE_TABLE=0/1`，并以 **PUBLIC** 方式挂在 `swinx` 目标上，使测试和下游目标看到与库一致的取值（`fun_test` 据此跳过只适用于 shared 的跨进程用例，并各自编译本模式的信号通道回归用例）。

不使用 swinx CMake 的自定义构建（如直接编译源码的第三方工程）可以不传该宏，`sharedmem.h` 会按 `__EMSCRIPTEN__ || SFR_PLATFORM || __IOS__ || __ANDROID__ || __OHOS__` 兜底为 1，其余为 0（macOS 兜底为共享内存表）。

### 5.2 SWINX_IPC_NAMESPACE

控制共享内存段、命名同步对象 FIFO、命名文件映射段和 fcntl 锁文件的**名字命名空间**。默认留空：首次 configure 时生成随机标识并写入缓存（形如 `soui-1a2b3c4d5e6f`），因此**同一份构建产生的进程可以互相看到命名对象，另一次独立构建（换机器、换目录、重新配置）不会命中同一批名字**。

local 模式下没有共享段、FIFO、表锁文件与命名对象的锁文件（见 §3.2(2′)）。因此该宏在 local 下只影响命名文件映射段的名字，对句柄表、同步对象的信号通道与内部锁都没有作用。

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
- 派生的名字示例：共享段 `/<ns>-gtable`（仅 shared）、命名文件映射 `/<ns>-filemap.<slot>`、FIFO `/tmp/<ns>-fifo.<slot>`（仅 shared）、共享内存表锁文件 `/tmp/<ns>-flock-<name>.lock`（仅 shared）、命名对象的 fcntl 锁文件 `/tmp/<ns>-flock-key-<key>.lock`（仅 shared，桌面平台）；
- 非 CMake 构建未注入该宏时，`sharedmem.h` 兜底为 `"soui"`（即所有此类构建共用同一批名字）；
- 更换命名空间后，旧命名空间遗留的共享段 / FIFO（仅 shared 构建产生）不会被自动清理，需要时手工删除（Linux 下 `/dev/shm/<ns>-*`，文件名含 `<ns>`）。

### 5.3 SWINX_HANDLE_TABLE_SIZE

槽位数，留空表示使用平台默认值（进程内表 64，共享内存表 256）：

```bash
# 单进程应用需要更多命名对象时调大，例如 1024 槽
cmake -S . -B build -DSWINX_HANDLE_TABLE_SIZE=1024
```

内存估算（以 wasm 布局 1152B/槽 计）：

| 槽位数 | 约占用 |
| --- | --- |
| 64（local 默认） | 72KB |
| 256（shared 默认） | 288KB |
| 1024 | 1.1MB |
| 65535（仅显式指定，旧 shared 默认） | 72MB |

默认槽位数（进程内表 64、共享内存表 256）限制的是**同时存在的命名对象总数**（事件、互斥量、信号量、文件映射、定时器合计）；匿名对象不占槽位。

### 5.4 确认当前构建的取值

```bash
grep -E '^SWINX_LOCAL_HANDLE_TABLE|^SWINX_HANDLE_TABLE_SIZE|^SWINX_IPC_NAMESPACE' build/CMakeCache.txt
ninja -C build -t commands swinx | grep -o 'SWINX_LOCAL_HANDLE_TABLE=[01]' | sort -u
ninja -C build -t commands swinx | grep -o 'SWINX_IPC_NAMESPACE=\\"[^"]*\\"' | sort -u
```

## 6. 行为影响与注意事项

- **跨进程的 `OpenXxx` 在 local 模式下不再成立**：另一个进程创建的命名对象在本进程内不可见，`OpenEventA` 等会返回失败（与 Windows 上"名字不存在"的表现一致）。
- **`components/SIpcObject` 在 iOS / Android / OHOS 上不可用**：这些平台默认使用进程内表；macOS 默认恢复共享内存表后命名对象可跨进程，但组件内依赖 HWND / 窗口消息的部分在 macOS 上仍不可用。
- **回归用例按构建配置分流**：`demos/fun_test/test_flock.cpp` 中 `named_objects_usable_after_abrupt_exit` 与 `startup_survives_crashed_lock_holder` 验证跨进程语义，local 构建下按成功跳过；`crash_holder_releases_flock` 与 `startup_probe` 两种构建都执行。信号通道另有一对对称用例：`shared_named_event_signal_channel`（仅 shared，同进程共享 FIFO + fork 子进程按名字 Open 后置位）与 `local_named_event_signal_channel`（仅 local，同进程共享匿名管道 + 独立进程不同名字不串信号）。内部锁另有一条 local 专属用例 `local_named_objects_create_no_lock_files`：创建并使用四种命名对象后，`/tmp` 下不得新增 `<ns>-flock-key-*.lock`。因此 `swinx_flock` 套件在 shared 构建是 5/5，local 构建是 6/6（其中 1 条按设计跳过）。对象级语义与互斥量递归 / 遗弃的用例放在 `test_sync.cpp`（`swinx_sync.*`，**三平台共用**，Windows 上对着系统 API 校准）：`named_handles_share_state_like_win32`、`mutex_recursion_matches_win32` 与 `mutex_abandoned_*` 共 6 条，两种构建都真实执行（跨进程那条只在 POSIX shared 编译），shared 23/23、local 22/22。设计与证据见《swinx-内核对象语义与跨平台验证》。
- **句柄不可跨进程传递**：即使 shared 模式，`HANDLE` 值也只在创建它的进程内有效，与 Windows 的 `DuplicateHandle` 行为需另行实现。
- **等待被遗弃的互斥量会晚一个轮询切片**：`WAIT_ABANDONED` 靠"所有者线程/进程是否还在"发现（`MutexData` 的 `pid_owner` + `owner_liveness`，见《跨平台 Windows 内核对象实现机制》§6.6.4），而线程退出不投递信号，所以等待**已被占用**的互斥量时 `select` 的超时被压到 50ms 一片。闲置互斥量有 token，不进入这条路径。
- **模式切换不迁移数据**：local ↔ shared 只影响后续运行，原来残留的共享段不会自动导入；shared 模式下布局不兼容的旧段会被 `magic` 检测并重建。
- **local 模式启动即分配整表**：64 槽约 72KB 一次性清零，另外为每槽分配一把 `std::recursive_mutex`；建表、建管道、建锁的过程都不访问文件系统；shared 模式依赖惰性分页，但首次建段和创建 FIFO 需要文件系统权限。
- **local 模式不产生共享段、FIFO 与锁文件**：命名同步对象走匿名管道，内部锁走槽位互斥量，进程退出后由内核回收 fd；旧版本 local 构建遗留的 `/tmp/<ns>-fifo.*` 与 `/tmp/<ns>-flock-key-*.lock` 不再被使用，可安全删除。
- **跨构建默认隔离**：`SWINX_IPC_NAMESPACE` 为每次独立配置生成随机标识，同一个 App 的多份旧版本、同机不同开发者的构建不会争用同一段共享内存或同名 FIFO；需要跨构建互通时必须显式指定相同命名空间。

## 7. 验证方法

```bash
# 1. 构建并确认宏取值（iOS / Android / OHOS / wasm / FreeRTOS 为 1，macOS / Linux 桌面为 0）
ninja -C build swinx
ninja -C build -t commands swinx | grep -o 'SWINX_LOCAL_HANDLE_TABLE=[01]' | sort -u
ninja -C build -t commands swinx | grep -o 'SWINX_IPC_NAMESPACE=[^ ]*' | sort -u

# 2. 跑句柄相关回归；shared 构建 swinx_flock 5/5、swinx_sync 23/23，
#    local 构建 6/6（1 条按设计跳过）、22/22
#    local 下 2 条跨进程用例按成功跳过，local_named_event_signal_channel 与
#    local_named_objects_create_no_lock_files 真实执行；
#    shared 下 shared_named_event_signal_channel 真实执行；
#    对象级语义 / 递归 / 遗弃用例在 swinx_sync 里，两种构建都真实执行
#    （跨进程遗弃那条只在 POSIX shared 编译）。
./build/bin/fun_test --gtest_filter='swinx_flock.*:swinx_sync.*'

# 3. 观察系统残留：local 模式既不应出现共享段，也不应新建 FIFO 或锁文件
ls /dev/shm | grep -i soui    # Linux shared 模式下可见（POSIX shm，名字含命名空间与槽位）
ls /tmp | grep -i soui        # FIFO、表锁与对象锁（flock-key-*）都只由 shared 产生
```

## 8. 相关代码与文档

- 表实现：`swinx/src/platform/posix/sysobjs.cpp`（`HandleData`、`TableHeader`、`GLobalHandleTable`、`LocalHandleTableLock`）
- 共享内存与锁：`swinx/src/sharedmem.h`、`swinx/src/platform/posix/sharedmem.cpp`
- 构建配置：`swinx/CMakeLists.txt`（`SWINX_LOCAL_HANDLE_TABLE`、`SWINX_HANDLE_TABLE_SIZE`、`SWINX_IPC_NAMESPACE`）
- 回归用例：`demos/fun_test/test_flock.cpp`（POSIX 专属）、`demos/fun_test/test_sync.cpp`（对象语义，三平台共用）
- 延伸阅读：《跨平台 Windows 内核对象实现机制》§5.1、《文件锁实现机制》、《swinx-内核对象语义与跨平台验证》
