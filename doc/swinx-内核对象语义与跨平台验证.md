# 内核对象语义对齐与跨平台验证

> 适用代码：`swinx/src/platform/posix/sysobjs.cpp`、`swinx/src/synhandle.h`、`swinx/src/handle.*`
> 对应用例：`demos/fun_test/test_sync.cpp`（三平台共用）、`demos/fun_test/test_flock.cpp`（POSIX 专属）
> 相关文档：《swinx-命名句柄表说明》《跨平台 Windows 内核对象实现机制》《文件锁实现机制》

## 1. 这份文档要解决什么

swinx 在 POSIX 上用"槽位 + 信号通道"复刻 Win32 的内核对象（事件 / 信号量 / 互斥量 / 可等待定时器 / 文件映射）。这类移植最容易出的不是崩溃，而是**语义悄悄偏离**：调用方按 MSDN 写代码，结果少了一层递归、少了一次唤醒、或者干脆死锁。

判断"有没有偏离"只有一个依据：Windows 自身。所以本项目采用的做法是——

- **同一份测试源码在三个平台编译**。Windows 上它执行的是系统 API（语义基准），Linux / macOS 上执行的是 swinx。断言完全相同，两边结果不一致就说明实现偏了。
- 用例里只允许出现 Win32 公共 API 和 C++ 标准库；平台差异只能体现为"这条用例在不在编译集合里"，不能体现为"断言值不一样"。
- 确实无法跨平台的场景（fork、锁文件是否落盘）单独隔离到 `test_flock.cpp`，并在注释里说明为什么它在 Windows 上没有对应用例（因为那是系统自身保证的行为，不是 swinx 要自证的东西）。

最近三次调整（local 槽位锁、互斥量递归、`WAIT_ABANDONED`）都按这个口径验证。下文先说对象模型，再逐项说明**解决了什么问题、为什么这么实现、拿什么证明与 Windows 一致**。

## 2. 对象模型速览

所有可等待对象都是"槽位里的状态 + 一根信号通道"：

| 对象 | 状态（槽位内） | 信号通道 | 等待时发生什么 |
|---|---|---|---|
| 事件（自动复位） | `bManualReset = FALSE` | token | 读掉一个 token，其余等待者继续阻塞 |
| 事件（手动复位） | `bManualReset = TRUE` | token | **不读 token**，所有等待者都立即通过，直到 `ResetEvent` 把 token 排空 |
| 信号量 | `sigCount` / `maxSignal` | 每个计数一个 token | 读掉一个 token 并 `sigCount--` |
| 互斥量 | `tid_owner` / `recursion` / `pid_owner` / `owner_liveness` | 释放时写一个 token | 读掉 token 并登记所有者 |
| 可等待定时器 | `liDueTime` / `lPeriod` | 到期写 token | 同事件 |
| 文件映射 | `size` / `offset` | （不参与等待） | — |

- **shared 构建**：槽位在共享内存表里，信号通道是 `/tmp/<ns>-fifo.<slot>`，跨进程可见。
- **local 构建**：表在进程堆上，信号通道是每槽一对匿名管道 `pipeFd[2]`，只在本进程可见。
- 两条后端的等待逻辑完全共用 `_SynHandle` 之上的代码，差别只在"fd 从哪来"。

**为什么用管道而不是条件变量**：`WaitForMultipleObjects` 要在一次 `select()` 里同时盯多个对象，条件变量做不到；管道 fd 天然可 `select`，并且跨进程（FIFO）与进程内（匿名管道）是同一种等待原语，上层不需要分支。

## 3. 三次调整：问题、做法、证据

### 3.1 命名对象的内部锁：从 fcntl 记录锁到槽位互斥量

**问题**：local 构建已经去掉了句柄表的共享段和 FIFO，但命名对象的 `GlobalMutex`（保护槽位里的 `sigCount`、`tid_owner`）仍然走 `TSemRwLock<1>` 的 fcntl 记录锁，每次 `init(key + slot + 10000)` 都会创建 `/tmp/<ns>-flock-key-<key>.lock`。结果是"号称不产生 IPC 资源"的构建仍然依赖 `/tmp` 可写，且留下文件残留。

**一个必须说清的事实**：这不是"补上原先缺失的线程互斥"。fcntl 记录锁的所有权属于**进程**，同进程内重复加锁会静默成功；但 shared 侧在 `TSemRwLock` 外面套了一层 `FlockGateState`（每个锁文件一份进程内 gate 互斥量 + `holders` 计数，见 `src/sharedmem.h` 顶部说明），线程间互斥本来就由那一层保证。local 把锁换成每槽一把 `std::recursive_mutex`，是**同一语义换本地原语**，收益是少一个文件、少一次 `open` + `fcntl`、不再依赖 `/tmp`。

**实现**：

```cpp
// 锁放在表对象上，不放进 HandleData：HandleData 必须保持 POD，
// 否则 new HandleData[N]() 的 value-init 就不再等价于"全部清零"。
class GLobalHandleTable {
    std::recursive_mutex *m_slotLocks;      // new std::recursive_mutex[N]
    std::recursive_mutex *getSlotLock(int idx);
};

struct GlobalMutex {                        // local 版
    std::recursive_mutex *m_mutex;
    void lock()   { if (m_mutex) m_mutex->lock(); }
    void unlock() { if (m_mutex) m_mutex->unlock(); }
};

// 三个调用点统一走这一行，绑什么由构建期决定
inline void initNamedObjectLock(GlobalMutex &mutex, int idx)
{
#if SWINX_LOCAL_HANDLE_TABLE
    mutex.init(s_globalHandleTable.getSlotLock(idx));
#else
    mutex.init(s_globalHandleTable.getHeader()->key + idx + 10000);
#endif
}
```

**证据 / 失败模式**：

- 手动探测：4 线程各 500 次 `ReleaseSemaphore`，两种构建都是 2000/2000 计数守恒、`lpPreviousCount` 无重复；只用裸 fcntl 的对照程序 20000 次里丢 9 次更新。
- 回归用例 `swinx_sync.named_handles_share_state_like_win32`：如果谁把 gate 层去掉，并发 `ReleaseSemaphore` 的 `lpPreviousCount` 会出现重复值，用例立刻失败。
- `swinx_flock.local_named_objects_create_no_lock_files`：创建并使用四种命名对象后，`/tmp` 下不得新增 `<ns>-flock-key-*.lock`。

### 3.2 互斥量递归计数

**Windows 语义**（`CreateMutex` / `WaitForSingleObject` / `ReleaseMutex`）：

1. 所有权属于**线程**，不属于 handle：同线程用另一个 handle（`OpenMutex` 得到的）再等，照样成功。
2. 同线程第 N 次等待成功时递归计数 +1，必须 `ReleaseMutex` N 次才真正释放。
3. 非所有者线程 `ReleaseMutex` 返回 `FALSE`；计数为 0 时再 `Release` 也返回 `FALSE`。
4. `bInitialOwner = TRUE` 创建时即持有 1 层。
5. `WaitForMultipleObjects` 选中一个已由本线程持有的互斥量时，同样计入一层。

**旧实现的问题**：`MutexData` 只有 `tid_owner`，同线程二次等待必然超时——管道里只有一个 token，第一次等待已经把它读掉了，第二次没有 token 可读。

**实现**：`MutexData` 增加 `LONG recursion`；`WaitForSingleObject` 在进入 `select` 之前先走 `tryAcquireReentrant()`（已持有则 +1 并立即返回 `WAIT_OBJECT_0`）；`ReleaseMutex` 递减计数，只有减到 0 才清所有者并写信号。`WaitForMultipleObjects` 更细一层：已持有的互斥量在进入 `select` 前从 fd 集合里摘掉并标记为满足，**真正被选中时**才 +1（`counted[]` 记账，避免 wait-any 里没被选中却凭空加了一层）。

**为什么不能只靠信号通道**：递归是"对象已被自己持有"的判定，不是"等到一个信号"。管道里没有 token 可等，所以这条路径必须在等待之前处理。

**证据**：`swinx_sync.mutex_recursion_matches_win32`（命名 / 匿名 / `bInitialOwner` / wait-any / wait-all 五种入口）与 `swinx_sync.named_handles_share_state_like_win32` 第 2 段（跨 handle 递归 + 非所有者释放失败）。两条在 Windows 上跑系统 API、在 Linux / macOS 上跑 swinx。

### 3.3 所有权判定必须 "tid + pid"

**这是一个真 bug，不是理论风险**：`GetCurrentThreadId()` 在 POSIX 上返回 `pthread_self()`，它的值**在不同进程之间会重复**（同一个可执行文件每根线程的 TLS 地址基本一致，`fork` 出来的子进程更是原样复制）。命名互斥量跨进程共享同一个槽位，早期实现只比线程 ID，于是会把"另一个进程的持有者"认成自己：递归获取直接成功、`ReleaseMutex` 也能随便通过，连"持有者已消失"都观察不到。

**实现**：`MutexData` 增加 `DWORD pid_owner`；所有权判定改为 tid **且** pid 同时匹配（`MutexOp::ownedByCurrentThread`），`ReleaseMutex` 的两处检查同样要求两者匹配（它在未加锁先查一次、加锁后再查一次，防的是"检查与递减之间被别人改状态"）。

**证据**：`swinx_sync.mutex_abandoned_by_exited_process`（shared 构建、fork 子进程持锁退出）。修复前这条用例会得到"自己持有"，表现为 `ReleaseMutex` 成功而等待者永远等不到。

### 3.4 `WAIT_ABANDONED`

**Windows 语义**：持有者**线程**结束时没有 `ReleaseMutex`，内核把互斥量标记为"遗弃"，下一个等待者立刻拿到 `WAIT_ABANDONED` 并成为新持有者（递归计数为 1）。`WaitForMultipleObjects` 的 wait-any 返回 `WAIT_ABANDONED_0 + i`，wait-all 返回 `WAIT_ABANDONED_0`。

**为什么 POSIX 上不会自动发生**：线程消失不会往 fd 里写任何字节，等待者只会一直阻塞到超时。必须**主动探活**。

**实现**（两部分）：

1. **同进程**：`ThreadLiveness` 给每根线程挂一条永久记录，`pthread_key_create` 的析构回调在线程退出时把 `alive` 置 `false`；互斥量只存记录地址，判定退化为一次原子读。不用 `pthread_kill(pthread_t, 0)` 是因为 `pthread_t` 在线程 join 之后会被复用，拿旧值去问会问到一个无关的活线程。记录只增不减、表本身 leak-on-purpose（线程退出可能晚于静态析构，删记录就是 use-after-free）。
2. **跨进程**：`pid_owner` 与当前进程不同时只能问"进程还在吗"——`kill(pid, 0)`（`EPERM` 也算活着）。Linux 上再补一条 `/proc/<pid>/stat` 的 `Z` 判定：zombie 进程的 PID 仍然存在，`kill` 照样成功，但它的内核对象早该视为已消失（Windows 上进程一终止对象就进入 signaled 状态，与被不被 reap 无关）。`/proc` 读不到就按活着处理。

**等待路径**：进入 `select` 前先查一次遗弃；等待**已被占用**的互斥量时把阻塞切片压到 `kAbandonPollMs = 50`，每片醒来重查一次。空闲互斥量管道里有 token，立刻返回，不进入轮询。`WaitForMultipleObjects` 同样 50ms 切片，并在每次等待前先做一次**零时延探测**（写进 `states` 的副本）：Win32 是按索引扫描对象状态，已就绪的对象必须优先于后面下标上的遗弃对象，否则 `WAIT_OBJECT_0 + i` 会变成 `WAIT_ABANDONED_0 + j`。

**证据**：`swinx_sync.mutex_abandoned_by_exited_owner`（等待前持有者已退出）、`mutex_abandoned_wakes_blocked_waiter`（等待中持有者才退出，且断言耗时 < 2s，防止"靠超时兜出来"）、`mutex_abandoned_in_wait_multiple`（wait-any 的 `WAIT_ABANDONED_0 + i`、wait-all 的 `WAIT_ABANDONED_0`）、`mutex_abandoned_by_exited_process`（跨进程，仅 POSIX shared）。

**残差（明确记录的差异）**：

| 差异 | 影响 | 为什么接受 |
|---|---|---|
| 遗弃最多晚 50ms 被发现 | 交接不是即时 | 移植层拿不到内核的线程退出钩子，只能轮询；50ms 是延迟与唤醒次数的折中 |
| 跨进程只能判到"进程"粒度 | 对方进程活着、只是那根线程退出了，本进程无从查证，只能等到超时 | 别的进程里的线程地址在本进程没有意义；这是 POSIX 没有跨进程线程句柄的必然结果 |
| macOS 上 zombie 持有者可能漏检 | 持有者进程已退出但父进程未 reap 时，`kill(pid,0)` 仍成功 | macOS 没有 `/proc`；实际场景里父进程通常很快 reap，且这一步只会"晚发现"，不会误判成遗弃 |
| wait-all 遇遗弃只接管被遗弃的那个互斥量 | 集合里其余对象是否一并收归己有，与 Windows 的行为差异**未做断言** | MSDN 对这个组合的描述不够明确，用例只覆盖单对象集合（`WaitForMultipleObjects(1, ...)`），不把不确定点写进断言 |

### 3.5 布局指纹：为什么 `sizeof` 不够

`MutexData` 从 `tid_t` 扩到 `tid_t + LONG + DWORD + UINT_PTR` 时，`HandleData` 的总大小**没有变**：槽位大小由 `szNick[MAX_PATH + 1]` 决定，联合体变大只是占用内部 padding。如果共享段的兼容性指纹只算 `sizeof(HandleData)`，旧构建留下的段会被当成新布局读，4 字节的 `MutexData` 会被当 24 字节解释——读到的是别人的名字字段。

所以 `tableMagic()` 除了尺寸还带一个**布局代数** `kTableLayoutVersion`（当前 3：1 = 初始，2 = 加递归计数，3 = 加 `pid_owner` / `owner_liveness`）。它必须跟着字段**语义**升，而不只是尺寸。旧段被判定不兼容后直接丢弃重建，用户不需要手工清理。

### 3.6 明确不做：`DuplicateHandle`

评估过一版"只复制本进程句柄"的实现，最终回滚。理由：`DuplicateHandle` 的核心用途是**把句柄传给另一个进程**（装进消息、继承给子进程），而 swinx 只有一棵句柄树，跨进程传递本来就不可行；能做的只剩"同进程再开一个句柄值"，收益接近于零，却要在 `_Handle` 上多加一层共享计数、并让 `CloseHandle` 的静态句柄早退路径变复杂。**显式缺失优于半实现**：头文件不提供声明，调用的代码直接编译失败，不会有人误以为它能跨进程。需要跨进程共享同一个对象时，正确做法是两边用**名字**各自 `Open`。

## 4. 三平台共用用例

### 4.1 判定规则

| 规则 | 原因 |
|---|---|
| 只用 Win32 公共 API，线程一律 `CreateThread`，临界区用 `CRITICAL_SECTION`，计数用 `InterlockedIncrement` | 保证 C++03 / VS2008 也能编（`<thread>` / `std::mutex` / `std::atomic` 是 C++11 才有的），且语义就是 Win32 语义 |
| 平台差异只能体现为"编不编译"，不能体现为"断言值不同" | 否则就失去了"两边对照"的意义 |
| 必须 fork 的场景（另一个进程持锁后消失）用 `#if !defined(_WIN32) && !SWINX_LOCAL_HANDLE_TABLE` 隔离 | Windows 上该语义由系统保证，没有可对照的 swinx 实现；local 构建下命名对象不跨进程 |
| 锁文件是否落盘这类**实现细节**用例只放 POSIX | Windows 没有 `/tmp`，也没有 fcntl 锁文件 |
| 对象名统一 `uniqueName(prefix + GetCurrentProcessId())` | 三平台上"同名对象"的作用域不同，带上 PID 可避免用例之间、以及与历史残留互相干扰 |

### 4.2 用例矩阵

`✓` = 编译并执行；`✗` = 不编译（带注释说明）。

| 用例（`swinx_sync.*`） | 覆盖的 Windows 语义 | Windows | Linux / macOS shared | Linux / macOS local |
|---|---|---|---|---|
| `event_auto_reset` / `event_initial_state` | 自动复位只放行一个；`bInitialState` 生效 | ✓ | ✓ | ✓ |
| `event_named_open` | 命名对象可被 `Open`，名字不存在则失败 | ✓ | ✓ | ✓（仅本进程） |
| `event_cross_thread` / `event_wait_timeout` | 跨线程唤醒；超时 | ✓ | ✓ | ✓ |
| `wait_multiple_all` / `wait_multiple_any` | 全满足 / 任一满足的返回码 | ✓ | ✓ | ✓ |
| `wait_multiple_any_preserves_other_signaled_objects` | wait-any 不吞掉其它已置位对象 | ✓ | ✓ | ✓ |
| `mutex_ownership` / `mutex_cross_thread` | 所有权属于线程；非所有者释放失败 | ✓ | ✓ | ✓ |
| `mutex_named_open` | 命名互斥量跨 handle 共享状态 | ✓ | ✓ | ✓ |
| `semaphore_counting` / `semaphore_initial_count` | 计数守恒、`maxSignal` 上限 | ✓ | ✓ | ✓ |
| `interlocked` / `soui_semaphore_notify` | 原子操作；`SSemaphore` 通知路径 | ✓ | ✓ | ✓ |
| **`named_handles_share_state_like_win32`** | 对象级状态跨 handle 共享 + 读改写原子（信号量 / 互斥量 / 自动复位事件） | ✓ | ✓ | ✓ |
| **`mutex_recursion_matches_win32`** | 递归计数、跨 handle、非所有者、`bInitialOwner`、wait-any / wait-all 计层 | ✓ | ✓ | ✓ |
| **`mutex_abandoned_by_exited_owner`** | 持有者线程先退出，等待者拿 `WAIT_ABANDONED` | ✓ | ✓ | ✓ |
| **`mutex_abandoned_wakes_blocked_waiter`** | 等待中持有者退出，唤醒并标记遗弃 | ✓ | ✓ | ✓ |
| **`mutex_abandoned_in_wait_multiple`** | wait-any 的 `WAIT_ABANDONED_0 + i`、wait-all 的 `WAIT_ABANDONED_0` | ✓ | ✓ | ✓ |
| `mutex_abandoned_by_exited_process` | 跨进程遗弃（fork 子进程带锁退出） | ✗ | ✓ | ✗ |

`swinx_flock.*`（全部 POSIX 专属，Windows 整文件 `#ifndef _WIN32`）：

| 用例 | 覆盖 | shared | local |
|---|---|---|---|
| `crash_holder_releases_flock` | 持有者被 `SIGKILL` 后 fcntl 锁由内核释放 | ✓ | ✓ |
| `named_objects_usable_after_abrupt_exit` | 崩溃后新进程仍能用句柄表 | ✓ | 跳过 |
| `startup_probe` | 启动期静态构造可取锁 | ✓ | ✓ |
| `startup_survives_crashed_lock_holder` | 崩溃的锁持有者不会卡死下一次启动 | ✓ | 跳过 |
| `shared_named_event_signal_channel` | FIFO 通道跨进程置位 | ✓ | ✗ |
| `local_named_event_signal_channel` | 匿名管道通道、不同名字不串信号 | ✗ | ✓ |
| `local_named_objects_create_no_lock_files` | 命名对象不产生 fcntl 锁文件 | ✗ | ✓ |

### 4.3 在 Windows 上跑同一份用例的意义

断言写的是"Windows 的行为"，不是"swinx 的行为"（例如 `WAIT_ABANDONED` 而不是某个内部状态码）。于是失败会指向两类完全不同的问题：

- **Windows 上失败** → 我们对 Windows 语义的理解错了，用例本身要改；
- **Linux / macOS 上失败、Windows 上通过** → swinx 实现偏离了基准，这是真缺陷。

编译层面的保证：`test_sync.cpp` 已用 `x86_64-w64-mingw32-g++ -std=c++03 -fsyntax-only -D_WIN32_WINNT=0x0601` 对着真实 Win32 头文件检查通过——注意是 **C++03**，用例里没有 `<thread>` / `std::mutex` / `std::atomic`，线程走 `CreateThread`，所以 VS2008 的 C++03 编译单元也能直接收进来（`-D_WIN32_WINNT=0x0601` 才有 `GetTickCount64`；计时用 `ULONGLONG` 而不是 `uint64_t`，后者不是 Win32 头文件保证可见的类型）。这只能证明"能在 Windows 工具链下编过"，**断言的校准必须在装了 Windows 的机器上实跑**——本文不宣称 Windows 侧已实测。

macOS 侧同理：它与 Linux 共用同一份源码，但差异点集中在 `kill(pid,0)` 的 zombie 判定（macOS 没有 `/proc`，走保守分支，见 3.4 残差表）。

## 5. 怎么跑

```bash
# 两种句柄表后端各一个构建目录
cmake -S . -B build              # shared（macOS / 桌面 Linux 默认）
cmake -S . -B build_local -DSWINX_LOCAL_HANDLE_TABLE=ON

# 只跑内核对象相关用例
./build/bin/fun_test        --gtest_filter='swinx_sync.*:swinx_flock.*'
./build_local/bin/fun_test  --gtest_filter='swinx_sync.*:swinx_flock.*'

# 全量无头门禁（含上面这些）
ctest --test-dir build -L '^soui-headless$' --output-on-failure

# 改了 swinx 的声明或实现后的 API 面门禁
python3 swinx/doc/tools/api_scan.py --check
```

当前基线（2026-12-12，Linux x86-64）：

| 构建 | `swinx_sync` | `swinx_flock` | 全量 `soui-headless` |
|---|---|---|---|
| shared（`build`） | 23/23 | 5/5 | 691 通过 / 0 失败（另 1 Disabled） |
| local（`build_local`） | 22/22 | 6/6（其中 1 条按设计跳过） | 691 通过 / 0 失败 |

Windows 侧的目标是同样的 `swinx_sync` 数字；`swinx_flock.*` 的源码整文件被 `#ifndef _WIN32` 排掉，二进制里没有任何一条——注意 CTest 是按源码文本注册的，这些条目仍会存在并"空跑通过"，不能当覆盖证据（见 `demos/fun_test/readme.md` 的说明）。

## 6. 相关代码与文档

| 主题 | 位置 |
|---|---|
| 句柄表两种后端、槽位布局、命名空间 | 《swinx-命名句柄表说明》§3.1 / §3.2 |
| 等待与通知的整体机制、同步对象实现 | 《跨平台 Windows 内核对象实现机制》§4–§6 |
| 互斥量递归与遗弃的细节 | 同上 §6.6.3 / §6.6.4 |
| fcntl 锁与 gate 层 | 《文件锁实现机制》 |
| 槽位锁、递归、遗弃的实现 | `swinx/src/platform/posix/sysobjs.cpp`（`ThreadLiveness` 196-262、`MutexData` 294-309、`MutexOp` 1148-1232、`WaitForSingleObject` 2529、`WaitForMultipleObjects` 2729） |
| 四个互斥量专用虚接口的取舍 | `swinx/src/synhandle.h` 顶部注释块 |
| 三平台共用用例 | `demos/fun_test/test_sync.cpp` |
| POSIX 专属用例（fork / 锁文件） | `demos/fun_test/test_flock.cpp` |
