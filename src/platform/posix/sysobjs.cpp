#include <windows.h>
#include <sys/stat.h>
#include <mutex>
#include <memory>
#include <map>
#include <vector>
#include <string>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <thread>
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <semaphore.h>
#include <uuid/uuid.h>
#include <sys/mman.h>
#include <locale.h>
#include <errno.h>
#include "ctypes.h"
#include "tostring.h"
#include "sharedmem.h"
#include "SwinxUtils.h"
#include "swinx_version.h"
#include "handle.h"
#include "synhandle.h"
#include "uimsg.h"
#include "log.h"
#define kLogTag "sysobjs"
using namespace swinx;

#ifdef __ANDROID__
#include <android/sharedmem.h>
#include <sys/mman.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include "make_shm_tmp_path.h"
// Android-specific shared memory implementation
// Android doesn't support POSIX shm_open/shm_unlink, so we use a hybrid approach:
// 1. Use ASharedMemory_create for new shared memory
// 2. Use temporary files as a fallback for named shared memory
// 3. Maintain a registry to track shared memory by name

struct AndroidSharedMemEntry
{
    std::string name;
    int fd;
    size_t size;
    int refCount;
};

static std::mutex s_androidShmMutex;
static std::map<std::string, AndroidSharedMemEntry *> s_androidShmRegistry;

static int android_shm_open(const char *name, int oflag, mode_t mode)
{
    std::lock_guard<std::mutex> lock(s_androidShmMutex);

    // Check if shared memory already exists in registry
    auto it = s_androidShmRegistry.find(name);
    if (it != s_androidShmRegistry.end())
    {
        // Open existing shared memory
        AndroidSharedMemEntry *entry = it->second;
        if (oflag & O_CREAT && !(oflag & O_EXCL))
        {
            // Open existing
            entry->refCount++;
            return dup(entry->fd);
        }
        else if (oflag & O_CREAT && (oflag & O_EXCL))
        {
            // Fail if exists and O_EXCL is set
            errno = EEXIST;
            return -1;
        }
        else
        {
            // Open existing
            entry->refCount++;
            return dup(entry->fd);
        }
    }

    // Shared memory doesn't exist
    if (oflag & O_CREAT)
    {
        // Create new shared memory using ASharedMemory_create
        // Use a default size that can be resized later
        size_t defaultSize = 4096;
        int fd = ASharedMemory_create(name, defaultSize);
        if (fd < 0)
        {
            // Fallback to temporary file
            char tempPath[256];
            swinx_make_shm_tmp_path(tempPath, sizeof(tempPath), name, getpid());

            int flags = O_RDWR | O_CREAT;
            if (oflag & O_EXCL)
                flags |= O_EXCL;

            fd = open(tempPath, flags, mode);
            if (fd < 0)
            {
                return -1;
            }

            // Set default size
            ftruncate(fd, defaultSize);
        }

        // Set protection flags
        int prot = 0;
        if (oflag & O_RDONLY)
            prot |= PROT_READ;
        if (oflag & O_RDWR)
            prot |= PROT_READ | PROT_WRITE;

        if (prot != 0)
        {
            ASharedMemory_setProt(fd, prot);
        }

        // Register the shared memory
        AndroidSharedMemEntry *entry = new AndroidSharedMemEntry();
        entry->name = name;
        entry->fd = fd;
        entry->size = defaultSize;
        entry->refCount = 1;
        s_androidShmRegistry[name] = entry;

        return dup(fd);
    }
    else
    {
        // Not found and not creating
        errno = ENOENT;
        return -1;
    }
}

static int android_shm_unlink(const char *name)
{
    std::lock_guard<std::mutex> lock(s_androidShmMutex);

    auto it = s_androidShmRegistry.find(name);
    if (it == s_androidShmRegistry.end())
    {
        errno = ENOENT;
        return -1;
    }

    AndroidSharedMemEntry *entry = it->second;

    // Close the original fd
    if (entry->fd >= 0)
    {
        close(entry->fd);
    }

    // Remove from registry
    s_androidShmRegistry.erase(it);
    delete entry;

    return 0;
}

// Redefine shm_open and shm_unlink for Android
#define shm_open   android_shm_open
#define shm_unlink android_shm_unlink

// Android-specific ftruncate for ASharedMemory
static int android_ftruncate(int fd, off_t length)
{
    // ASharedMemory doesn't support ftruncate after creation
    // We need to recreate with new size if needed
    // For now, just return success (size is set at creation)
    return 0;
}

// Redefine ftruncate for Android if needed
#ifndef ftruncate
#define ftruncate android_ftruncate
#endif

#endif //__ANDROID__

/* ---------------------------------------------------------- 线程存活表
 *
 * 互斥量的 WAIT_ABANDONED 语义要求能回答"持有者线程还在不在"。POSIX 上没有
 * 现成探针：pthread_kill 要一个 pthread_t，而 pthread_t 在线程 join 之后会被
 * 复用，拿旧值去问会问到一个无关的活线程（于是"遗弃"永远检测不到）。这里给
 * 每根线程挂一条永久记录，线程退出时由 pthread_key 的析构回调把 alive 置 false，
 * 互斥量只存记录地址，判断退化为一次原子读。
 *
 * 两条刻意的取舍：
 *   1. 记录只增不减（每线程一条，几十字节）——互斥量可能长期握着旧地址，删掉
 *      就是 use-after-free；
 *   2. 表本身用函数局部 static 且没有析构函数（leak-on-purpose）——线程退出可能
 *      晚于静态析构，见 AGENTS.md §5。
 */
struct ThreadLiveness
{
    std::atomic<bool> alive;
    // 所有记录串成一条链挂在 registry 上：线程退出后 pthread 的 TLS 不再指向
    // 记录，如果没人引用它，valgrind 会把它算成 definitely lost。挂到全局链表
    // 之后它是"still reachable"，与仓库里 leak-on-purpose 的其它单例同口径。
    ThreadLiveness *next;
    ThreadLiveness()
        : alive(true)
        , next(nullptr)
    {
    }
};

static void onThreadLivenessExit(void *p)
{
    // 线程正常返回/调用 pthread_exit 时执行；进程被 kill -9 则整进程消失，
    // 跨进程那条路径由 kill(pid,0) 兜底。记录本身不释放（可能仍被互斥量引用）。
    ((ThreadLiveness *)p)->alive.store(false);
}

struct ThreadLivenessRegistry
{
    pthread_key_t key;
    std::mutex listLock;
    ThreadLiveness *head;
    ThreadLivenessRegistry()
        : head(nullptr)
    {
        pthread_key_create(&key, onThreadLivenessExit);
    }
};

static ThreadLivenessRegistry &threadLivenessRegistry()
{
    static ThreadLivenessRegistry s_registry;
    return s_registry;
}

// 取当前线程的记录（首次调用时创建）。互斥量在"拿到所有权"的每条路径上都会
// 调它一次，所以必须是快路径：pthread_getspecific 是一次 TLS 读。
static ThreadLiveness *currentThreadLiveness()
{
    ThreadLivenessRegistry &registry = threadLivenessRegistry();
    ThreadLiveness *rec = (ThreadLiveness *)pthread_getspecific(registry.key);
    if (!rec)
    {
        rec = new ThreadLiveness();
        pthread_setspecific(registry.key, rec);
        std::lock_guard<std::mutex> lock(registry.listLock);
        rec->next = registry.head;
        registry.head = rec;
    }
    return rec;
}

enum
{
    kKey_SharedMem = 0x00110207, // key for shared memory
    // 句柄表槽位数。默认值按平台分档（见 sharedmem.h）：
    //   进程内表（wasm / FreeRTOS / iOS / Android / OHOS）64 槽，共享内存表（macOS / 桌面 Linux）65535 槽。
    // 想在构建期调整就用 CMake 的 -DSWINX_HANDLE_TABLE_SIZE=<n>；
    // 这里的宏在未定义时回落到平台默认值，所以源码不需要分支。
    kGlobal_Handle_Size = SWINX_HANDLE_TABLE_SIZE,
};

// 命名 IPC 资源（FIFO / 命名文件映射 / 全局句柄表共享内存）统一带构建期命名空间
// （SWINX_IPC_NAMESPACE，定义见 sharedmem.h）：同一份构建的多个进程共享，不同
// 构建（换机器、换目录、重新 configure）之间名字不同，互不命中。
// local（进程内）句柄表不跨进程共享命名对象，信号通道改用匿名管道，不创建 FIFO。
#if !SWINX_LOCAL_HANDLE_TABLE
static const char *kFifoRoot = "/tmp";
static const char *kFifoNameTemplate = "/tmp/" SWINX_IPC_NAMESPACE "-fifo.%d";
#endif
static const char *kFileMapNameTemplate = "/" SWINX_IPC_NAMESPACE "-filemap.%d";
static const char *kGlobalShareMemName = "/" SWINX_IPC_NAMESPACE "-gtable";
struct EventData
{
    BOOL bManualReset;
};
struct SemaphoreData
{
    LONG sigCount;
    LONG maxSignal;
};

struct MutexData
{
    tid_t tid_owner;
    // 递归获取计数（Windows 的 Mutex 语义）：2 表示同一线程 Wait 了两次，
    // 必须 Release 两次才真正释放。bInitialOwner 创建时即 1。
    LONG recursion;
    // 遗弃检测（WAIT_ABANDONED）。tid_owner 只能回答"是谁"，回答不了"还在不在"，
    // 所以另记两份信息：
    //   pid_owner      持有者所在进程。与当前进程不同时用 kill(pid,0) 探活，
    //                  这也是命名互斥量跨进程遗弃的唯一线索。
    //   owner_liveness 持有线程在存活表里的记录地址（见 ThreadLiveness）。只有
    //                  pid_owner == 当前进程时才可以解引用，别的进程里的地址在
    //                  本进程没有意义。
    DWORD pid_owner;
    UINT_PTR owner_liveness;
};

struct FileMapData
{
    UINT uFlags;
    LARGE_INTEGER size;
    LARGE_INTEGER offset;
    LARGE_INTEGER mappedSize;
};

// 等待一个"有持有者"的互斥量时，阻塞切片的上界。遗弃只能靠探活发现，而线程
// 退出不会往管道里投任何东西，所以必须周期性醒来重查一次：
//   - 只有**已被占用**的互斥量才按这个粒度切片（空闲的互斥量本来就有 token，
//     立刻返回，不进入轮询）；
//   - 50ms 是延迟与唤醒次数的折中：Windows 的交接是内核事件驱动的、近似即时，
//     移植层拿不到那个钩子，代价只能是"遗弃最多晚 50ms 被发现"。
static const DWORD kAbandonPollMs = 50;

// 持有者是否还活着。pid_owner == 0 表示没有持有者（已释放或从未获取）。
static bool mutexOwnerAlive(const MutexData *data)
{
    if (data->tid_owner == 0 || data->pid_owner == 0)
        return true;

    if (data->pid_owner == (DWORD)GetCurrentProcessId())
    {
        // 同进程：问存活表。记录指针指向别的进程地址时没有意义，但那种情况
        // 已经被上面的 pid 比较挡掉了。
        if (data->owner_liveness == 0)
            return true; // 老数据/未登记：按活着处理，不让等待者误判成遗弃
        return ((ThreadLiveness *)data->owner_liveness)->alive.load();
    }

#if defined(__EMSCRIPTEN__)
    // 浏览器里没有第二个进程，命名对象也不跨进程，不存在"别的进程死了"。
    return true;
#else
    errno = 0;
    if (kill((pid_t)data->pid_owner, 0) != 0)
        return errno == EPERM; // EPERM = 进程在、只是无权向它发信号

#if defined(__linux__)
    // zombie：进程已经退出但父进程还没 reap，PID 仍然存在，kill(pid,0) 照样成功。
    // Windows 上进程一终止它的内核对象就进入 signaled 状态，与"是否被 reap"无关，
    // 所以这里用 /proc 的进程状态补上这一课（'Z' 视为已死）。读不到 /proc 就按
    // 活着处理：宁可晚一个轮询切片发现遗弃，也不要把活锁误判成遗弃。
    char path[64];
    snprintf(path, sizeof(path), "/proc/%u/stat", (unsigned)data->pid_owner);
    FILE *f = fopen(path, "r");
    if (!f)
        return true;
    char buf[512] = { 0 };
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    // 格式：pid (comm) state ...；comm 里可能有空格和括号，从最后一个 ')' 之后取
    const char *p = strrchr(buf, ')');
    if (p && p[1] == ' ' && p[2] == 'Z')
        return false;
    return true;
#else
    return true;
#endif
#endif
}

struct TimerData
{
    BOOL bManualReset;
    BOOL bPeriodic;
    LARGE_INTEGER liDueTime;
    LONG lPeriod;
    HANDLE hTimerQueue;
    PVOID lpCompletionRoutine;
    PVOID lpArgToCompletionRoutine;
    BOOL fResume;
};

struct HandleData
{
    int type;
    int nRef;
    char szName[100];
    char szNick[MAX_PATH + 1];
    union {
        EventData eventData;
        SemaphoreData semaphoreData;
        MutexData mutexData;
        FileMapData fmData;
        TimerData timerData;
    } data;
#if SWINX_LOCAL_HANDLE_TABLE
    // 进程内表专用：命名对象的信号通道用匿名管道，不再创建 FIFO 文件。
    // 同一个槽位会被 Create/Open 出来的多个 handle 实例引用，它们必须共享
    // 同一对 fd，否则本进程内 SetEvent 的信号传不到另一个 handle。
    // -1 表示该槽位尚未创建管道；最后一个引用释放时关闭并复位。
    int pipeFd[2];
#endif
};

#pragma pack(push, 4)
struct TableHeader
{
    uint32_t key;
    uint32_t totalSize;
    uint32_t used;
    uint32_t magic; // layout fingerprint, see tableMagic()
};
#pragma pack(pop)

// Layout fingerprint stored in the table header. POSIX shm objects survive
// the death of their creating process (a killed process never runs its
// destructors, so the segment stays until shm_unlink or reboot). If that
// stale segment was written by a build whose HandleData/TableHeader layout
// differs from ours, interpreting its bytes with our layout produces bogus
// slot types: objects get created but findExistedHandleDataIndex() never
// finds them again (its early-break fires on garbage slots). Mixing
// sizeof(HandleData) into the magic makes any layout change detectable, so
// the table can discard the stale segment and recreate it from scratch.
// 槽位布局代数：结构体"字节数"没变但字段语义变了也要 +1。
// MutexData 加 recursion 字段就是这种情形 —— HandleData 的总大小由 szNick[MAX_PATH+1]
// 决定，union 变大不一定改变 sizeof，仅靠 sizeof 的指纹抓不到旧段。
//   1: 初始布局
//   2: MutexData 增加 recursion（互斥量递归计数）
//   3: MutexData 增加 pid_owner / owner_liveness（互斥量遗弃检测）
static const uint32_t kTableLayoutVersion = 3;
static const uint32_t kTableMagicBase = 0x534F5549u; // 'SOUI'
static uint32_t tableMagic()
{
    return kTableMagicBase + (uint32_t)sizeof(HandleData) + (kTableLayoutVersion << 16);
}

/*--------------------------------------------------------------
global table layout:
table total length: 4 bytes
table used : 4 bytes
next mutex key: 4 bytes
table data: HandleData *
---------------------------------------------------------------*/
// 进程内句柄表的锁（仅 SWINX_LOCAL_HANDLE_TABLE 使用）。单进程里既没有跨进程
// 互斥需求，句柄表的临界区又都很短，所以读写都走同一把互斥量，不做读写分离。
// 用 recursive_mutex 而不是 mutex：改造前 wasm 走的是 fcntl 记录锁，同一进程
// 重复加锁永远返回成功（只是计数），个别路径因此可能是嵌套取锁的；换成不可重入
// 锁会把"静默通过"变成死锁，这里保持原来宽松的语义。
struct LocalHandleTableLock : ISemRwLock
{
    std::recursive_mutex mutex;
    void lockShared() override
    {
        mutex.lock();
    }
    void unlockShared() override
    {
        mutex.unlock();
    }
    void lockExclusive() override
    {
        mutex.lock();
    }
    void unlockExclusive() override
    {
        mutex.unlock();
    }
};

class GLobalHandleTable {
#if SWINX_LOCAL_HANDLE_TABLE
    LocalHandleTableLock m_lock;
    TableHeader m_localHeader;
#else
    SharedMemory *m_sharedMem;
#endif
    TableHeader *m_header;
    HandleData *m_table;
    uint32_t m_key;
#if SWINX_LOCAL_HANDLE_TABLE
    // 每槽一把进程内互斥量，供命名对象的 GlobalMutex 绑定（见其定义）。放在表里
    // 而不是 HandleData 里，一是保持槽位布局仍是 POD（构造期的 value-init 语义），
    // 二是不用为一个只在本进程内可见的对象去开 fcntl 锁文件。
    std::recursive_mutex *m_slotLocks;
#endif

  public:
    GLobalHandleTable(const char *name, uint32_t maxObjects, uint32_t key)
        : m_header(nullptr)
        , m_table(nullptr)
#if SWINX_LOCAL_HANDLE_TABLE
        , m_slotLocks(nullptr)
#endif
    {
        setlocale(LC_ALL, "zh_CN.UTF-8"); // init locale

#if SWINX_LOCAL_HANDLE_TABLE
        // 进程内表：没有共享内存、没有持久段、没有锁文件。value-init 一次到位
        // （HandleData 是 POD，零初始化即 type == HUnknown），不必逐槽置位。
        (void)name;
        m_table = new HandleData[maxObjects]();
        m_slotLocks = new std::recursive_mutex[maxObjects];
        for (uint32_t i = 0; i < maxObjects; i++)
        {
            m_table[i].pipeFd[0] = -1;
            m_table[i].pipeFd[1] = -1;
        }
        m_localHeader.key = key;
        m_localHeader.totalSize = maxObjects;
        m_localHeader.used = 0;
        m_localHeader.magic = tableMagic();
        m_header = &m_localHeader;
        m_key = key;
#else
        const uint32_t dwSize = maxObjects * sizeof(HandleData) + sizeof(TableHeader);
        for (int attempt = 0; attempt < 2; attempt++)
        {
            m_sharedMem = new SharedMemory();
            SharedMemory::InitStat ret = m_sharedMem->init(name, dwSize);
            if (!ret)
            {
                delete m_sharedMem;
                m_sharedMem = nullptr;
                return;
            }
            getRwLock()->lockExclusive();
            m_header = (TableHeader *)m_sharedMem->buffer();
            m_table = (HandleData *)(m_header + 1);
            if (ret == SharedMemory::Existed)
            {
                // census: how many slots actually hold an object
                uint32_t actual = 0;
                for (uint32_t i = 0; i < maxObjects; i++)
                {
                    if (m_table[i].type != HUnknown)
                        actual++;
                }
                const bool layoutMismatch = m_header->key != key || m_header->totalSize != maxObjects || m_header->used > maxObjects || m_header->magic != tableMagic();
                const bool countMismatch = m_header->used != actual;
                if (layoutMismatch)
                {
                    // stale segment from an incompatible build (see
                    // tableMagic()): drop it and retry once with a fresh,
                    // zero-initialized one
                    getRwLock()->unlockExclusive();
                    delete m_sharedMem;
                    m_sharedMem = nullptr;
                    m_header = nullptr;
                    m_table = nullptr;
                    if (shm_unlink(name) != 0 && errno != ENOENT)
                    {
                        perror("shm_unlink(stale global table)");
                    }
                    printf("[swinx] global handle table: discarded stale shm segment "
                           "written by an incompatible build, recreating (%s)\n",
                           name);
                    continue;
                }
                if (countMismatch)
                {
                    // used drifted from the slot bytes (crash mid
                    // create/destroy). used < actual is what once made
                    // findExistedHandleDataIndex's early break skip live
                    // entries; used > actual is harmless but drifts. Repair
                    // instead of discarding so objects of concurrently
                    // running processes stay intact.
                    printf("[swinx] global handle table: inconsistent used counter "
                           "(used=%u, actual=%u), repaired (%s)\n",
                           m_header->used, actual, name);
                    m_header->used = actual;
                }
            }
            if (ret == SharedMemory::Created)
            {
                // init global table
                m_header->key = key;
                m_header->totalSize = maxObjects;
                m_header->used = 0;
                m_header->magic = tableMagic();
                HandleData *tbl = m_table;
                for (uint32_t i = 0; i < maxObjects; i++)
                {
                    tbl->type = HUnknown;
                    tbl++;
                }
            }
            m_key = key;
            getRwLock()->unlockExclusive();
            return;
        }
#endif // SWINX_LOCAL_HANDLE_TABLE
    }
    ~GLobalHandleTable()
    {
        // 必须先停掉并 join SIGCHLD 排水线程：它在普通上下文里经 CreateEventA
        // 访问本表及同步对象，若进程退出时仍在运行会撞上正在销毁的成员。
        // atexit 兜底不保证跨 DSO 的全局 LIFO（实测 "mutex lock failed"），
        // 这里在对象仍完整的第一行完成关停，重复调用是幂等的。
        swinx_stop_sigchld_drain_thread();
#if SWINX_LOCAL_HANDLE_TABLE
        // 表与槽位锁一起释放：进程退出时残留的 handle 已不会再取锁，顺序不影响行为。
        delete[] m_table;
        m_table = nullptr;
        m_header = nullptr;
        delete[] m_slotLocks;
        m_slotLocks = nullptr;
#else
        if (m_sharedMem)
        {
            assert(m_key == m_header->key);
            delete m_sharedMem;
            m_sharedMem = nullptr;
        }
#endif
    };

    TableHeader *getHeader()
    {
        return m_header;
    }
    HandleData *getHandleData(int iHandle)
    {
        assert(m_table);
        return m_table + iHandle;
    }

#if SWINX_LOCAL_HANDLE_TABLE
    // 槽位独占的进程内互斥量。同一槽位可能被多个 handle 引用（Create + 多次
    // Open），它们必须互斥；fcntl 记录锁是进程级的，对同进程内多个线程根本不
    // 互斥，所以 local 构建不能沿用 TSemRwLock。
    std::recursive_mutex *getSlotLock(int iHandle)
    {
        assert(m_slotLocks);
        assert(iHandle >= 0 && (uint32_t)iHandle < getHeader()->totalSize);
        return m_slotLocks + iHandle;
    }
#endif

    int findExistedHandleDataIndex(const char *name, int type)
    {
        // Deliberately scans EVERY slot - no early break on header->used.
        // The old early break (objs == used) was only correct while "used"
        // exactly equaled the number of live slots. A process killed mid
        // create/destroy leaves "used" transiently out of sync with the
        // slot bytes; an overshoot just made lookups slow, but an undershoot
        // made the break fire BEFORE the live entry - the entry was in the
        // table yet never found (Create succeeded, Open returned NULL).
        // Scanning 65535 int-sized type fields costs microseconds, so the
        // counter is not worth the fragility.
        HandleData *data = getHandleData(0);
        for (uint32_t i = 0, maxObj = getHeader()->totalSize; i < maxObj; i++, data++)
        {
            if (data->type == type && strcmp(data->szNick, name) == 0)
            {
                return i;
            }
        }
        return -1;
    }

    int findAvailableHandleDataIndex()
    {
        HandleData *data = getHandleData(0);
        for (uint32_t i = 0, maxObj = getHeader()->totalSize; i < maxObj; i++)
        {
            if (data->type == HUnknown)
            {
                return i;
            }
            data++;
        }
        return -1;
    }

    ISemRwLock *getRwLock()
    {
#if SWINX_LOCAL_HANDLE_TABLE
        return &m_lock;
#else
        return m_sharedMem->getRwLock();
#endif
    }

    uint32_t &getTableUsed()
    {
        assert(m_header);
        return getHeader()->used;
    }
};

static GLobalHandleTable s_globalHandleTable(kGlobalShareMemName, kGlobal_Handle_Size, kKey_SharedMem);

#if SWINX_LOCAL_HANDLE_TABLE
// local 构建里命名对象只在本进程内可见，保护它的锁也只需要进程内互斥，因此绑定
// 槽位独占的 recursive_mutex（GLobalHandleTable::getSlotLock），不再像 shared 那
// 样用 fcntl 记录锁。这样 local 构建完全不产生 /tmp/<ns>-flock-key-<key>.lock。
//
// 互斥语义与 shared 等价，不是"补上原先缺失的互斥"：fcntl 记录锁的所有权属于
// 进程（同进程内重复加锁静默成功），但 shared 的实现外面套了一层 FlockGateState
// （见 src/sharedmem.h 顶部：每锁文件一份进程内 gate 互斥量 + holders 计数），
// 线程间互斥由那一层保证。这里的槽位 recursive_mutex 只是把同一件事换成本地
// 原语：少一个锁文件、少一次 open + fcntl，也不再依赖 /tmp 可写。
// 实测两种构建下 4 线程各 500 次 ReleaseSemaphore 都是 2000/2000 计数守恒、
// lpPreviousCount 无重复；裸 fcntl 对照会丢更新。
//
// 用 recursive 而不是 mutex：readSignal() 自带一次 lock/unlock（bLock 默认 true），
// 现有调用点靠 readSignal(false) 显式避开嵌套（见 SemaphoreOp::onWaitDone）。用
// recursive 只是让将来不慎写成嵌套路径时退化为"可重入"而不是死锁；shared 侧的
// gate 是不可重入 std::mutex，两种后端在这一点上刻意保留差异（local 更宽松）。
// LocalHandleTableLock 出于同样理由也用 recursive。
struct GlobalMutex
{
    std::recursive_mutex *m_mutex;
    GlobalMutex()
        : m_mutex(nullptr)
    {
    }
    void init(std::recursive_mutex *pMutex)
    {
        m_mutex = pMutex;
    }
    void lock()
    {
        if (m_mutex)
            m_mutex->lock();
    }
    void unlock()
    {
        if (m_mutex)
            m_mutex->unlock();
    }
};

// 三个调用点（NamedWaitbleObj / FileMapObject 的两处）只需要"绑定到槽位"，
// 具体绑什么是构建期决定的，收在这里免得每处各写一遍 #if。
inline void initNamedObjectLock(GlobalMutex &mutex, int idx)
{
    mutex.init(s_globalHandleTable.getSlotLock(idx));
}
#else
struct GlobalMutex : TSemRwLock<1>
{
    void lock()
    {
        lockExclusive();
    }
    void unlock()
    {
        unlockExclusive();
    }
};

// shared：命名对象由不同进程共用，互斥必须跨进程，锁落在
// /tmp/<ns>-flock-key-<key>.lock 的 fcntl 记录锁上（持锁进程退出时内核自动释放）。
inline void initNamedObjectLock(GlobalMutex &mutex, int idx)
{
    mutex.init(s_globalHandleTable.getHeader()->key + idx + 10000);
}
#endif

struct NoNameWaitbleObj : _SynHandle
{
    std::recursive_mutex mutex;
    int fd[2];
    NoNameWaitbleObj()
    {
        fd[0] = fd[1] = -1;
    }

    ~NoNameWaitbleObj()
    {
        if (fd[0] != -1)
            close(fd[0]);
        if (fd[1] != -1)
            close(fd[1]);
    }

    void lock() override
    {
        mutex.lock();
    }
    void unlock() override
    {
        mutex.unlock();
    }
    int getReadFd() override
    {
        return fd[0];
    }

    int getWriteFd() override
    {
        return fd[1];
    }

    bool init(LPCSTR pszName __attribute__((unused)), void *initData) override
    {
        bool bRet = pipe(fd) != -1;
        if (!bRet)
            return false;
        onInit(nullptr, initData);
        return true;
    }
    virtual void onInit(HandleData *pData, void *initData) = 0;

    virtual LPCSTR getName() const override
    {
        return nullptr;
    }
};

struct NamedWaitbleObj : _SynHandle
{
    int index;
    GlobalMutex mutex;
#if SWINX_LOCAL_HANDLE_TABLE
    // local 表：信号通道是槽位持有的匿名管道，同一槽位的多个 handle 实例共享。
    int *pipeFd;
#else
    int fifo;
#endif
    NamedWaitbleObj()
        : index(-1)
#if SWINX_LOCAL_HANDLE_TABLE
        , pipeFd(nullptr)
#else
        , fifo(-1)
#endif
    {
    }

    ~NamedWaitbleObj()
    {
        if (index != -1)
        {
            // update global table
            s_globalHandleTable.getRwLock()->lockExclusive();
            HandleData *pData = s_globalHandleTable.getHandleData(index);
#if SWINX_LOCAL_HANDLE_TABLE
            // 管道 fd 属于槽位而非单个 handle：只有最后一个引用释放时才
            // 关闭，否则同进程内其它 handle 的信号通道会被提前关掉。
            if (pipeFd != nullptr && --pData->nRef == 0)
            {
                close(pipeFd[0]);
                close(pipeFd[1]);
                pipeFd[0] = pipeFd[1] = -1;
                pData->type = HUnknown;
                --s_globalHandleTable.getTableUsed();
            }
#else
            if (fifo != -1)
            {
                close(fifo);
            }
            if (--pData->nRef == 0)
            {
                unlink(pData->szName);
                pData->type = HUnknown;
                --s_globalHandleTable.getTableUsed();
            }
#endif
            s_globalHandleTable.getRwLock()->unlockExclusive();
        }
    }

    void lock() override
    {
        mutex.lock();
    }
    void unlock() override
    {
        mutex.unlock();
    }

    int getReadFd() override
    {
#if SWINX_LOCAL_HANDLE_TABLE
        return pipeFd ? pipeFd[0] : -1;
#else
        return fifo;
#endif
    }

    int getWriteFd() override
    {
#if SWINX_LOCAL_HANDLE_TABLE
        return pipeFd ? pipeFd[1] : -1;
#else
        return fifo;
#endif
    }

    HandleData *handleData()
    {
        assert(index != -1);
        return s_globalHandleTable.getHandleData(index);
    }

    bool init2(int idx)
    {
        HandleData *pData = s_globalHandleTable.getHandleData(idx);
#if SWINX_LOCAL_HANDLE_TABLE
        // 进程内命名对象不需要 FIFO 文件：按槽位建一对匿名管道，
        // Create/Open 出来的 handle 共享它，信号只在进程内传递。
        if (pData->pipeFd[0] == -1)
        {
            if (pipe(pData->pipeFd) != 0)
            {
                perror("pipe");
                return false;
            }
        }
        pipeFd = pData->pipeFd;
        pData->nRef++;
#else
        errno = NOERROR;

        mkdir(kFifoRoot, 0666); // make sure fifo root is valid
        int ret = mkfifo(pData->szName, 0666);
        if (ret != NOERROR && errno != EEXIST)
        {
            perror("mkfifo");
            return false;
        }
        fifo = open(pData->szName, O_RDWR);
        if (fifo == -1)
        {
            perror("open fifo");
            return false;
        }
        pData->nRef++;
#endif
        initNamedObjectLock(mutex, idx);
        this->index = idx;
        return true;
    }

    bool init(LPCSTR pszName, void *initData) override
    {
        s_globalHandleTable.getRwLock()->lockExclusive();
        bool bExisted = true;
        (void)bExisted;
        int index = s_globalHandleTable.findExistedHandleDataIndex(pszName, type);
        if (index == -1)
        {
            s_globalHandleTable.getTableUsed()++;
            index = s_globalHandleTable.findAvailableHandleDataIndex();
            assert(index != -1);
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            strcpy(pData->szNick, pszName);
#if !SWINX_LOCAL_HANDLE_TABLE
            sprintf(pData->szName, kFifoNameTemplate, index);
#endif
            pData->type = type;
            pData->nRef = 0;
            onInit(pData, initData);
            bExisted = false;
        }
        assert(index != -1);
        if (!init2(index))
        {
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            pData->type = HUnknown;
            pData->nRef = 0;
            s_globalHandleTable.getTableUsed()--;
            s_globalHandleTable.getRwLock()->unlockExclusive();
            SetLastError(ERROR_INVALID_PARAMETER);
            return false;
        }
        s_globalHandleTable.getRwLock()->unlockExclusive();
        return true;
    }

    virtual void onInit(HandleData *pData, void *initData) = 0;

    virtual LPCSTR getName() const override
    {
        if (index == -1)
        {
            return nullptr;
        }
        else
        {
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            return pData->szNick;
        }
    }
};

struct NoNameEvent
    : NoNameWaitbleObj
    , EventData
{
    NoNameEvent()
    {
        type = HEvent;
    }
    void onInit(HandleData *pData __attribute__((unused)), void *initData) override
    {
        memcpy((EventData *)this, initData, sizeof(EventData));
    }
    void *getData() override
    {
        return (EventData *)this;
    }
};

struct NamedEvent : NamedWaitbleObj
{
    NamedEvent()
    {
        type = HNamedEvent;
    }
    void onInit(HandleData *pData, void *initData) override
    {
        memcpy(&pData->data.eventData, initData, sizeof(EventData));
    }
    void *getData() override
    {
        return &handleData()->data.eventData;
    }
};

struct NoNameSemaphore
    : NoNameWaitbleObj
    , SemaphoreData
{
    NoNameSemaphore()
    {
        type = HSemaphore;
    }
    void onInit(HandleData *pData __attribute__((unused)), void *initData) override
    {
        memcpy((SemaphoreData *)this, initData, sizeof(SemaphoreData));
    }
    void *getData() override
    {
        return (SemaphoreData *)this;
    }
};

struct NamedSemaphore : NamedWaitbleObj
{
    NamedSemaphore()
    {
        type = HNamedSemaphore;
    }

    void onInit(HandleData *pData, void *initData) override
    {
        memcpy(&pData->data.semaphoreData, initData, sizeof(SemaphoreData));
    }

    void *getData() override
    {
        return &handleData()->data.semaphoreData;
    }
};

struct NoNameMutex
    : NoNameWaitbleObj
    , MutexData
{
    NoNameMutex()
    {
        type = HMutex;
    }
    void onInit(HandleData *pData __attribute__((unused)), void *initData) override
    {
        memcpy((MutexData *)this, initData, sizeof(MutexData));
    }
    void *getData() override
    {
        return (MutexData *)this;
    }
};

struct NamedMutex : NamedWaitbleObj
{
    NamedMutex()
    {
        type = HNamedMutex;
    }
    void onInit(HandleData *pData, void *initData) override
    {
        memcpy(&pData->data.mutexData, initData, sizeof(MutexData));
    }
    void *getData() override
    {
        return &handleData()->data.mutexData;
    }
};

template <typename T>
struct EventOp : T
{
    bool onWaitDone() override
    {
        EventData *data = (EventData *)T::getData();
        if (data->bManualReset)
            return true;
        // clear all signals
        int signals = 0;
        while (T::readSignal())
            signals++;
        return signals > 0;
    }
};

template <typename T>
struct SemaphoreOp : T
{
    bool init(LPCSTR pszName, void *initData) override
    {
        if (!T::init(pszName, initData))
            return false;
        SemaphoreData *data = (SemaphoreData *)T::getData();
        for (LONG i = 0, cnt = data->sigCount; i < cnt; i++)
        {
            T::writeSignal();
        }
        return true;
    }

    bool onWaitDone() override
    {
        bool ret = false;
        T::lock();
        SemaphoreData *data = (SemaphoreData *)T::getData();
        if (data->sigCount > 0)
        {
            ret = T::readSignal(false);
            if (ret)
            {
                data->sigCount--;
            }
        }
        T::unlock();
        return ret;
    }
};

template <typename T>
struct MutexOp : T
{
    // 所有权 = 同一进程 + 同一线程。只比线程 ID 不够：`GetCurrentThreadId()`
    // 返回的是 pthread_self()，它的值在不同进程里会重复（同一个可执行文件
    // 每根线程的 TLS 地址基本一致，fork 出来的子进程更是原样复制），于是
    // 命名互斥量在 shared 构建下会把"另一个进程的持有者"认成自己 —— 递归
    // 获取直接成功、ReleaseMutex 也能随便过。pid_owner 是这个判定的必需项。
    static bool ownedByCurrentThread(MutexData *data)
    {
        return data->tid_owner != 0 && data->tid_owner == GetCurrentThreadId() && data->pid_owner == GetCurrentProcessId();
    }

    bool isOwnedByCurrentThread() override
    {
        T::lock();
        MutexData *data = (MutexData *)T::getData();
        bool bOwned = ownedByCurrentThread(data);
        T::unlock();
        return bOwned;
    }

    bool tryAcquireReentrant() override
    {
        T::lock();
        MutexData *data = (MutexData *)T::getData();
        bool bOwned = ownedByCurrentThread(data);
        if (bOwned)
        {
            data->recursion++;
        }
        T::unlock();
        return bOwned;
    }

    bool onWaitDone() override
    {
        // 取信号与写所有者必须在同一临界区内完成：否则刚被唤醒的线程可能与
        // 正在释放上一个持有者的线程交错，把 tid_owner 覆盖回 0。
        T::lock();
        bool ret = T::readSignal(false);
        MutexData *data = (MutexData *)T::getData();
        if (ret)
        {
            data->tid_owner = GetCurrentThreadId();
            data->recursion = 1;
            data->pid_owner = GetCurrentProcessId();
            data->owner_liveness = (UINT_PTR)currentThreadLiveness();
        }
        T::unlock();
        return ret;
    }

    bool isAbandonable() override
    {
        T::lock();
        MutexData *data = (MutexData *)T::getData();
        bool bRet = data->tid_owner != 0;
        T::unlock();
        return bRet;
    }

    bool tryAcquireAbandoned() override
    {
        T::lock();
        MutexData *data = (MutexData *)T::getData();
        bool bTaken = false;
        if (data->tid_owner != 0 && !mutexOwnerAlive(data))
        {
            // Windows：WAIT_ABANDONED 的调用方直接成为新持有者，递归计数为 1。
            data->tid_owner = GetCurrentThreadId();
            data->recursion = 1;
            data->pid_owner = GetCurrentProcessId();
            data->owner_liveness = (UINT_PTR)currentThreadLiveness();
            // 遗弃者没有走 ReleaseMutex，通道里可能留着它上一次释放投递的字节
            // （或者干脆是空的）。接管时清干净，否则我们会"自带一个信号"，
            // 下一次等待直接返回 WAIT_OBJECT_0 而没真正拿到锁。
            while (T::readSignal(false))
            {
            }
            bTaken = true;
        }
        T::unlock();
        return bTaken;
    }
};

typedef EventOp<NoNameEvent> NoNameEventObj;
typedef EventOp<NamedEvent> NamedEventObj;
typedef SemaphoreOp<NoNameSemaphore> NoNameSemaphoreObj;
typedef SemaphoreOp<NamedSemaphore> NamedSemaphoreObj;
typedef MutexOp<NoNameMutex> NoNameMutexObj;
typedef MutexOp<NamedMutex> NamedMutexObj;

struct NoNameTimer
    : NoNameWaitbleObj
    , TimerData
{
    NoNameTimer()
    {
        type = HTimer;
    }
    void onInit(HandleData *pData __attribute__((unused)), void *initData) override
    {
        memcpy((TimerData *)this, initData, sizeof(TimerData));
    }
    void *getData() override
    {
        return (TimerData *)this;
    }
};

struct NamedTimer : NamedWaitbleObj
{
    NamedTimer()
    {
        type = HNamedTimer;
    }
    void onInit(HandleData *pData, void *initData) override
    {
        memcpy(&pData->data.timerData, initData, sizeof(TimerData));
    }
    void *getData() override
    {
        return &handleData()->data.timerData;
    }
};

template <typename T>
struct TimerOp : T
{
    bool onWaitDone() override
    {
        TimerData *data = (TimerData *)T::getData();
        if (data->bManualReset)
            return true;
        // clear all signals
        int signals = 0;
        while (T::readSignal())
            signals++;
        return signals > 0;
    }
};

typedef TimerOp<NoNameTimer> NoNameTimerObj;
typedef TimerOp<NamedTimer> NamedTimerObj;

//------------------------------------------------------------
// Timer related APIs

HANDLE WINAPI CreateWaitableTimerA(LPSECURITY_ATTRIBUTES lpTimerAttributes __attribute__((unused)), BOOL bManualReset, LPCSTR lpTimerName)
{
    if (lpTimerName && *lpTimerName)
    {
        NamedTimerObj *timer = new NamedTimerObj();
        TimerData data = { bManualReset, FALSE, {}, 0, NULL, NULL, NULL, FALSE };
        if (!timer->init(lpTimerName, &data))
        {
            delete timer;
            return NULL;
        }
        return NewSynHandle(timer);
    }
    else
    {
        NoNameTimerObj *timer = new NoNameTimerObj();
        TimerData data = { bManualReset, FALSE, {}, 0, NULL, NULL, NULL, FALSE };
        if (!timer->init(NULL, &data))
        {
            delete timer;
            return NULL;
        }
        return NewSynHandle(timer);
    }
}

HANDLE WINAPI CreateWaitableTimerW(LPSECURITY_ATTRIBUTES lpTimerAttributes __attribute__((unused)), BOOL bManualReset, LPCWSTR lpTimerName)
{
    if (lpTimerName && *lpTimerName)
    {
        std::string strName;
        tostring(lpTimerName, -1, strName);
        NamedTimerObj *timer = new NamedTimerObj();
        TimerData data = { bManualReset, FALSE, {}, 0, NULL, NULL, NULL, FALSE };
        if (!timer->init(strName.c_str(), &data))
        {
            delete timer;
            return NULL;
        }
        return NewSynHandle(timer);
    }
    else
    {
        NoNameTimerObj *timer = new NoNameTimerObj();
        TimerData data = { bManualReset, FALSE, {}, 0, NULL, NULL, NULL, FALSE };
        if (!timer->init(NULL, &data))
        {
            delete timer;
            return NULL;
        }
        return NewSynHandle(timer);
    }
}

//------------------------------------------------------------------------
// Waitable-timer real scheduling.
//
// A single background thread owns all armed timers. SetWaitableTimer
// registers the handle with its deadline; when the deadline is reached the
// timer's pipe is signalled once and periodic timers are re-armed at
// due+period. Entries hold a reference on the handle (AddHandleRef) so a
// timer closed by its owner before the deadline stays alive until the
// scheduler drops it. APC completion routines are not supported (swinx has
// no alertable-wait infrastructure); they are logged and ignored.
//------------------------------------------------------------------------
struct TimerSchedEntry
{
    // the outer handle (ref-counted via AddHandleRef), NOT the _SynHandle:
    // AddHandleRef/CloseHandle only accept HANDLE.
    HANDLE hTimer;
    std::chrono::steady_clock::time_point due;
    LONG periodMs;
};

static std::mutex s_timerSchedMutex;
static std::condition_variable s_timerSchedCv;
static std::map<HANDLE, TimerSchedEntry> s_timerSched;
static bool s_timerSchedStarted = false;
static bool s_timerSchedStop = false;
static std::thread s_timerSchedThread;

static void timer_sched_loop()
{
    std::unique_lock<std::mutex> lock(s_timerSchedMutex);
    for (;;)
    {
        if (s_timerSchedStop)
        {
            // process is exiting: drop the scheduler's references on timers
            // that never fired, then leave (the guard below joins us)
            std::vector<HANDLE> abandoned;
            for (auto &e : s_timerSched)
                abandoned.push_back(e.second.hTimer);
            s_timerSched.clear();
            lock.unlock();
            for (HANDLE h : abandoned)
                CloseHandle(h);
            lock.lock();
            return;
        }
        if (s_timerSched.empty())
        {
            s_timerSchedCv.wait(lock);
            continue;
        }
        auto now = std::chrono::steady_clock::now();
        std::chrono::steady_clock::time_point earliest = s_timerSched.begin()->second.due;
        for (auto &e : s_timerSched)
        {
            if (e.second.due < earliest)
                earliest = e.second.due;
        }
        if (earliest > now)
            s_timerSchedCv.wait_until(lock, earliest);

        now = std::chrono::steady_clock::now();
        std::vector<HANDLE> firedOnce;
        for (auto it = s_timerSched.begin(); it != s_timerSched.end();)
        {
            if (it->second.due <= now)
            {
                // the scheduler holds a reference, so the handle is alive;
                // re-resolve the _SynHandle each time ( HANDLE <-> _SynHandle
                // are different types and must not be mixed ).
                _SynHandle *syn = GetSynHandle(it->second.hTimer);
                if (syn)
                    syn->writeSignal();
                if (it->second.periodMs > 0)
                {
                    // catch up on missed periods, keep at least one period gap
                    do
                    {
                        it->second.due += std::chrono::milliseconds(it->second.periodMs);
                    } while (it->second.due <= now);
                    ++it;
                }
                else
                {
                    firedOnce.push_back(it->second.hTimer);
                    it = s_timerSched.erase(it);
                }
            }
            else
            {
                ++it;
            }
        }
        // release the scheduler's references outside the lock: CloseHandle
        // only takes the handle's own mutex, but keep the nesting trivial.
        lock.unlock();
        for (HANDLE h : firedOnce)
            CloseHandle(h);
        lock.lock();
    }
}

static void timer_sched_start()
{
    std::lock_guard<std::mutex> lock(s_timerSchedMutex);
    if (s_timerSchedStarted || s_timerSchedStop)
        return;
    s_timerSchedStarted = true;
    // keep the thread object so the process can join it at exit
    s_timerSchedThread = std::thread(timer_sched_loop);
}

// Stops and joins the scheduler thread at process exit. Declared after the
// mutex/cv/thread statics above, so during static destruction it runs first
// and the thread is gone before its synchronization primitives are destroyed
// (a detached thread still blocked in cv.wait at that point is undefined
// behaviour and can hang or crash the exit path).
class TimerSchedGuard {
  public:
    ~TimerSchedGuard()
    {
        {
            std::lock_guard<std::mutex> lock(s_timerSchedMutex);
            s_timerSchedStop = true;
        }
        s_timerSchedCv.notify_all();
        if (s_timerSchedThread.joinable())
        {
            s_timerSchedThread.join();
        }
    }
};
static TimerSchedGuard s_timerSchedGuard;

BOOL WINAPI SetWaitableTimer(HANDLE hTimer, const LARGE_INTEGER *lpDueTime, LONG lPeriod, PTIMERAPCROUTINE lpCompletionRoutine, LPVOID lpArgToCompletionRoutine, BOOL fResume)
{
    _SynHandle *synHandle = GetSynHandle(hTimer);
    if (!synHandle)
        return FALSE;

    TimerData *data = (TimerData *)synHandle->getData();
    if (!data)
        return FALSE;

    data->bPeriodic = (lPeriod != 0);
    if (lpDueTime)
        data->liDueTime = *lpDueTime;
    data->lPeriod = lPeriod;
    data->lpCompletionRoutine = (PVOID)lpCompletionRoutine;
    data->lpArgToCompletionRoutine = lpArgToCompletionRoutine;
    data->fResume = fResume;
    if (lpCompletionRoutine)
        SLOG_STMW() << "SetWaitableTimer: completion routines (APC) are not supported, ignored";

    // Compute the absolute deadline.
    //   lpDueTime.QuadPart < 0 : relative time, 100ns units
    //   lpDueTime.QuadPart > 0 : absolute FILETIME (1601 epoch, 100ns units)
    LONGLONG q = lpDueTime ? lpDueTime->QuadPart : 0;
    auto now = std::chrono::steady_clock::now();
    std::chrono::steady_clock::time_point due = now;
    if (q < 0)
    {
        due = now + std::chrono::nanoseconds(-q * 100);
    }
    else if (q > 0)
    {
        // FILETIME (1601) to UNIX epoch offset, expressed in 100ns units.
        LONGLONG delta = q - 116444736000000000LL;
        if (delta > 0)
            due = now + std::chrono::nanoseconds(delta * 100);
    }

    timer_sched_start();
    {
        std::lock_guard<std::mutex> lock(s_timerSchedMutex);
        if (s_timerSchedStop) // scheduler already shut down (process exiting)
            return FALSE;
        auto it = s_timerSched.find(hTimer);
        if (it != s_timerSched.end())
        {
            it->second.due = due;
            it->second.periodMs = lPeriod;
        }
        else
        {
            // hold a scheduler reference (on the HANDLE, not the _SynHandle)
            // so the handle stays alive even if the owner closes it before
            // the deadline
            AddHandleRef(hTimer);
            TimerSchedEntry entry = { hTimer, due, lPeriod };
            s_timerSched[hTimer] = entry;
        }
    }
    s_timerSchedCv.notify_all();

    return TRUE;
}

BOOL WINAPI CancelWaitableTimer(HANDLE hTimer)
{
    _SynHandle *synHandle = GetSynHandle(hTimer);
    if (!synHandle)
        return FALSE;

    TimerData *data = (TimerData *)synHandle->getData();
    if (!data)
        return FALSE;

    data->bPeriodic = FALSE;
    data->lPeriod = 0;
    data->lpCompletionRoutine = NULL;
    data->lpArgToCompletionRoutine = NULL;

    // disarm the scheduled entry, then clear any pending signals
    bool wasScheduled = false;
    {
        std::lock_guard<std::mutex> lock(s_timerSchedMutex);
        auto it = s_timerSched.find(hTimer);
        if (it != s_timerSched.end())
        {
            s_timerSched.erase(it);
            wasScheduled = true;
        }
    }
    s_timerSchedCv.notify_all();
    if (wasScheduled)
        CloseHandle(hTimer); // drop the scheduler's reference (HANDLE, not _SynHandle)

    while (synHandle->readSignal())
        ;

    return TRUE;
}

// Timer Queue implementation
class TimerQueue {
  public:
    TimerQueue()
        : m_nextTimerId(1)
    {
    }

    ~TimerQueue()
    {
        // Clean up all timers，并等待回调退出：调用方（如 wke）可能随后卸载自身镜像
        std::vector<std::shared_ptr<void>> timers = RemoveAllTimers();
        for (auto &info : timers)
            WaitTimer(info);
    }

    BOOL CreateTimer(PHANDLE phNewTimer, WAITORTIMERCALLBACK Callback, PVOID Parameter, DWORD DueTime, DWORD Period, ULONG Flags)
    {
        HANDLE hTimer = CreateWaitableTimer(NULL, FALSE, NULL);
        if (!hTimer)
            return FALSE;

        std::shared_ptr<TimerInfo> info = std::make_shared<TimerInfo>();
        info->hTimer = hTimer;
        info->Callback = Callback;
        info->Parameter = Parameter;
        info->DueTime = DueTime;
        info->Period = Period;
        info->Flags = Flags;

        UINT timerId = m_nextTimerId++;
        m_timers[timerId] = info;

        *phNewTimer = (HANDLE)(UINT_PTR)timerId;

        LARGE_INTEGER liDueTime;
        liDueTime.QuadPart = -((LONGLONG)DueTime * 10000); // Convert to 100ns intervals
        if (!SetWaitableTimer(hTimer, &liDueTime, Period, NULL, NULL, FALSE))
            return FALSE;

        // SetWaitableTimer only signals the handle; nothing waits on it here, so the
        // callback would never run. Real Win32 invokes it on a thread-pool thread once
        // the due time elapses, so dispatch it from a worker thread of our own.
        // 线程不 detach：删除定时器时 join，确保回调不会在调用方卸载代码后仍被执行。
        info->thread = std::thread([info]() { info->run(); });

        return TRUE;
    }

    BOOL ChangeTimer(HANDLE hTimer, DWORD DueTime, DWORD Period)
    {
        UINT timerId = (UINT)(UINT_PTR)hTimer;
        auto it = m_timers.find(timerId);
        if (it == m_timers.end())
            return FALSE;

        it->second->DueTime = DueTime;
        it->second->Period = Period;

        LARGE_INTEGER liDueTime;
        liDueTime.QuadPart = -((LONGLONG)DueTime * 10000); // Convert to 100ns intervals
        return SetWaitableTimer(it->second->hTimer, &liDueTime, Period, NULL, NULL, FALSE);
    }

    // 摘除定时器并取消等待，返回其 TimerInfo（以不透明指针形式），
    // 由调用方在释放队列锁之后调用 WaitTimer 等待回调退出。
    std::shared_ptr<void> RemoveTimer(HANDLE hTimer)
    {
        UINT timerId = (UINT)(UINT_PTR)hTimer;
        auto it = m_timers.find(timerId);
        if (it == m_timers.end())
            return std::shared_ptr<void>();

        std::shared_ptr<TimerInfo> info = it->second;
        info->cancel();
        CloseHandle(info->hTimer);
        m_timers.erase(it);
        return info;
    }

    std::vector<std::shared_ptr<void>> RemoveAllTimers()
    {
        std::vector<std::shared_ptr<void>> all;
        for (auto &timer : m_timers)
        {
            timer.second->cancel();
            CloseHandle(timer.second->hTimer);
            all.push_back(timer.second);
        }
        m_timers.clear();
        return all;
    }

    static void WaitTimer(const std::shared_ptr<void> &info)
    {
        if (info)
            std::static_pointer_cast<TimerInfo>(info)->waitForExit();
    }

  private:
    struct TimerInfo
    {
        HANDLE hTimer;
        WAITORTIMERCALLBACK Callback;
        PVOID Parameter;
        DWORD DueTime;
        DWORD Period;
        ULONG Flags;
        std::mutex mutex;
        std::condition_variable cv;
        bool cancelled = false;
        std::thread thread; // 执行回调的线程，删除定时器时 join

        void cancel()
        {
            {
                std::lock_guard<std::mutex> lock(mutex);
                cancelled = true;
            }
            cv.notify_all();
            CancelWaitableTimer(hTimer);
        }

        void waitForExit()
        {
            if (!thread.joinable())
                return;
            // 回调里删除自身时不能 join 自己；也不能留下 joinable 的 std::thread，
            // 否则 run() 末尾释放最后一个 shared_ptr 时会 std::terminate。
            // detach 后 lambda 捕获的 shared_ptr 仍把 TimerInfo 保活到 run() 返回。
            if (thread.get_id() == std::this_thread::get_id())
            {
                thread.detach();
                return;
            }
            thread.join();
        }

        void run()
        {
            std::unique_lock<std::mutex> lock(mutex);
            auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(DueTime);
            for (;;)
            {
                if (cv.wait_until(lock, deadline, [this]() { return cancelled; }))
                    return;
                DWORD period = Period;
                lock.unlock();
                Callback(Parameter, TRUE);
                lock.lock();
                if (cancelled || period == 0)
                    return;
                deadline += std::chrono::milliseconds(period);
            }
        }
    };

    std::map<UINT, std::shared_ptr<TimerInfo>> m_timers;
    UINT m_nextTimerId;
};

static std::map<HANDLE, TimerQueue *> s_timerQueues;
static std::mutex s_timerQueueMutex;

BOOL WINAPI DeleteTimerQueue(HANDLE hTimerQueue)
{
    if (!hTimerQueue || hTimerQueue == (HANDLE)1)
        return FALSE;

    TimerQueue *queue = NULL;
    {
        std::lock_guard<std::mutex> lock(s_timerQueueMutex);
        auto it = s_timerQueues.find(hTimerQueue);
        if (it == s_timerQueues.end())
            return FALSE;
        queue = it->second;
        s_timerQueues.erase(it);
    }

    // DeleteTimerQueue 按 Win32 语义不等待回调完成。TimerInfo 由回调线程
    // 捕获的 shared_ptr 保活，队列对象本身可以立即释放。
    std::vector<std::shared_ptr<void>> timers = queue->RemoveAllTimers();
    (void)timers;
    delete queue;

    return TRUE;
}

BOOL WINAPI DeleteTimerQueueEx(HANDLE hTimerQueue, HANDLE hCompletionEvent)
{
    if (!hTimerQueue || hTimerQueue == (HANDLE)1)
        return FALSE;

    TimerQueue *queue = NULL;
    {
        std::lock_guard<std::mutex> lock(s_timerQueueMutex);
        auto it = s_timerQueues.find(hTimerQueue);
        if (it == s_timerQueues.end())
            return FALSE;
        queue = it->second;
        s_timerQueues.erase(it);
    }

    // 先摘除队列阻止新定时器注册，再在锁外等待所有回调退出。
    // hCompletionEvent == INVALID_HANDLE_VALUE 时 Win32 要求同步等待；这里对 NULL
    // 也等待，避免调用方卸载自身镜像后定时器线程仍在执行其代码（wke 退出即如此）。
    std::vector<std::shared_ptr<void>> timers = queue->RemoveAllTimers();
    for (auto &info : timers)
        TimerQueue::WaitTimer(info);
    delete queue;

    // If completion event is provided, signal it
    if (hCompletionEvent && hCompletionEvent != INVALID_HANDLE_VALUE)
    {
        SetEvent(hCompletionEvent);
    }

    return TRUE;
}

HANDLE WINAPI CreateTimerQueue(void)
{
    static UINT_PTR nextQueueId = 2; // Start from 2 to avoid conflict with simplified implementation

    TimerQueue *queue = new TimerQueue();
    if (!queue)
        return NULL;

    std::lock_guard<std::mutex> lock(s_timerQueueMutex);
    HANDLE queueId = (HANDLE)nextQueueId++;
    s_timerQueues[queueId] = queue;

    return queueId;
}

BOOL WINAPI CreateTimerQueueTimer(PHANDLE phNewTimer, HANDLE hTimerQueue, WAITORTIMERCALLBACK Callback, PVOID Parameter, DWORD DueTime, DWORD Period, ULONG Flags)
{
    if (!phNewTimer)
        return FALSE;

    // Handle simplified implementation case
    if (hTimerQueue == (HANDLE)1)
    {
        HANDLE hTimer = CreateWaitableTimer(NULL, FALSE, NULL);
        if (!hTimer)
            return FALSE;

        *phNewTimer = hTimer;

        LARGE_INTEGER liDueTime;
        liDueTime.QuadPart = -((LONGLONG)DueTime * 10000); // Convert to 100ns intervals
        return SetWaitableTimer(hTimer, &liDueTime, Period, NULL, NULL, FALSE);
    }

    std::lock_guard<std::mutex> lock(s_timerQueueMutex);
    auto it = s_timerQueues.find(hTimerQueue);
    if (it == s_timerQueues.end())
        return FALSE;

    return it->second->CreateTimer(phNewTimer, Callback, Parameter, DueTime, Period, Flags);
}

BOOL WINAPI ChangeTimerQueueTimer(HANDLE hTimerQueue, HANDLE hTimer, DWORD DueTime, DWORD Period)
{
    // Handle simplified implementation case
    if (hTimerQueue == (HANDLE)1)
    {
        LARGE_INTEGER liDueTime;
        liDueTime.QuadPart = -((LONGLONG)DueTime * 10000); // Convert to 100ns intervals
        return SetWaitableTimer(hTimer, &liDueTime, Period, NULL, NULL, FALSE);
    }

    std::lock_guard<std::mutex> lock(s_timerQueueMutex);
    auto it = s_timerQueues.find(hTimerQueue);
    if (it == s_timerQueues.end())
        return FALSE;

    return it->second->ChangeTimer(hTimer, DueTime, Period);
}

BOOL WINAPI DeleteTimerQueueTimer(HANDLE hTimerQueue, HANDLE hTimer, HANDLE hCompletionEvent)
{
    // Handle simplified implementation case
    if (hTimerQueue == (HANDLE)1)
    {
        BOOL result = CancelWaitableTimer(hTimer) && CloseHandle(hTimer);
        if (hCompletionEvent && hCompletionEvent != INVALID_HANDLE_VALUE)
        {
            SetEvent(hCompletionEvent);
        }
        return result;
    }

    std::shared_ptr<void> info;
    {
        std::lock_guard<std::mutex> lock(s_timerQueueMutex);
        auto it = s_timerQueues.find(hTimerQueue);
        if (it == s_timerQueues.end())
            return FALSE;
        info = it->second->RemoveTimer(hTimer);
    }
    if (!info)
        return FALSE;

    // 等待正在执行的回调退出后再返回：wke 等在删除定时器后立即卸载自身镜像，
    // 若回调仍在执行其代码，会因为指令已被 unmap 而崩溃。
    TimerQueue::WaitTimer(info);

    if (hCompletionEvent && hCompletionEvent != INVALID_HANDLE_VALUE)
    {
        SetEvent(hCompletionEvent);
    }
    return TRUE;
}

struct FileMapObject
{
    int index;
    HandleData localFmd;
    GlobalMutex mutex;
    int fd;
    void *ptr;
    FileMapObject()
        : index(-1)
        , fd(-1)
        , ptr(nullptr)
    {
    }

    ~FileMapObject()
    {
        if (index != -1)
        {
            if (ptr != nullptr)
            {
                // unmap now
                UnmapViewOfFile(ptr);
            }
            // update global table
            s_globalHandleTable.getRwLock()->lockExclusive();
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            if (--pData->nRef == 0)
            {
                shm_unlink(pData->szName);
                pData->type = HUnknown;
                --s_globalHandleTable.getTableUsed();
            }
            s_globalHandleTable.getRwLock()->unlockExclusive();
        }
    }

    void lock()
    {
        if (index != -1)
            mutex.lock();
    }
    void unlock()
    {
        if (index != -1)
            mutex.unlock();
    }

    void init3(int fd_, FileMapData fmd)
    {
        fd = fd_;
        localFmd.data.fmData = fmd;
    }

    HandleData *handleData()
    {
        if (index == -1)
        {
            return &localFmd;
        }
        else
        {
            return s_globalHandleTable.getHandleData(index);
        }
    }

    bool init2(int idx)
    {
        HandleData *pData = s_globalHandleTable.getHandleData(idx);
        FileMapData &fmData = pData->data.fmData;
        int flag = 0;
        switch (fmData.uFlags)
        {
        case PAGE_READONLY:
        case PAGE_EXECUTE_READ:
            flag = O_RDONLY;
            break;
        case PAGE_EXECUTE_READWRITE:
        case PAGE_READWRITE:
            flag = O_RDWR;
            break;
        }

#ifdef __ANDROID__
        // Android-specific: Use ASharedMemory_create for new shared memory
        // First try to open existing from registry
        {
            std::lock_guard<std::mutex> lock(s_androidShmMutex);
            auto it = s_androidShmRegistry.find(pData->szName);
            if (it != s_androidShmRegistry.end())
            {
                // Open existing shared memory
                AndroidSharedMemEntry *entry = it->second;
                this->fd = dup(entry->fd);
                if (this->fd >= 0)
                {
                    errno = NOERROR;
                    pData->nRef++;
                    entry->refCount++;
                    initNamedObjectLock(mutex, idx);
                    this->index = idx;
                    return true;
                }
            }
        }

        // Create new shared memory with correct size
        size_t memSize = fmData.size.QuadPart > 0 ? fmData.size.QuadPart : 4096;
        int fd = ASharedMemory_create(pData->szName, memSize);
        if (fd < 0)
        {
            // Fallback to temporary file
            char tempPath[256];
            swinx_make_shm_tmp_path(tempPath, sizeof(tempPath), pData->szName, getpid());

            int flags = O_RDWR | O_CREAT | O_TRUNC;
            fd = open(tempPath, flags, 0666);
            if (fd < 0)
            {
                return false;
            }

            // Set size
            if (ftruncate(fd, memSize) == -1)
            {
                close(fd);
                return false;
            }
        }
        else
        {
            // Set protection flags
            int prot = 0;
            if (flag & O_RDONLY)
                prot |= PROT_READ;
            if (flag & O_RDWR)
                prot |= PROT_READ | PROT_WRITE;

            if (prot != 0)
            {
                ASharedMemory_setProt(fd, prot);
            }

            // Register the shared memory
            std::lock_guard<std::mutex> lock(s_androidShmMutex);
            AndroidSharedMemEntry *entry = new AndroidSharedMemEntry();
            entry->name = pData->szName;
            entry->fd = fd;
            entry->size = memSize;
            entry->refCount = 1;
            s_androidShmRegistry[pData->szName] = entry;
        }

        this->fd = fd;
#else
        // Non-Android platforms use shm_open
        int fd = shm_open(pData->szName, flag, 0666);
        if (fd == -1)
        {
            fd = shm_open(pData->szName, O_CREAT | flag, 0666);
            if (fd == -1)
                return false;
            if (ftruncate(fd, fmData.size.QuadPart) == -1)
            {
                close(fd);
                perror("ftruncate");
                return false;
            }
        }
        this->fd = fd;
#endif

        errno = NOERROR;
        pData->nRef++;
        initNamedObjectLock(mutex, idx);
        this->index = idx;
        return true;
    }

    bool init(LPCSTR pszName, void *initData)
    {
        s_globalHandleTable.getRwLock()->lockExclusive();
        bool bExisted = true;
        (void)bExisted;
        int index = s_globalHandleTable.findExistedHandleDataIndex(pszName, HFileMap);
        if (index == -1)
        {
            s_globalHandleTable.getTableUsed()++;
            index = s_globalHandleTable.findAvailableHandleDataIndex();
            assert(index != -1);
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            strcpy(pData->szNick, pszName);
            sprintf(pData->szName, kFileMapNameTemplate, index);
            pData->type = HFileMap;
            pData->nRef = 0;
            memcpy(&pData->data.fmData, initData, sizeof(FileMapData));
            bExisted = false;
        }
        assert(index != -1);
        if (!init2(index))
        {
            HandleData *pData = s_globalHandleTable.getHandleData(index);
            pData->type = HUnknown;
            pData->nRef = 0;
            s_globalHandleTable.getTableUsed()--;
            s_globalHandleTable.getRwLock()->unlockExclusive();
            SetLastError(ERROR_INVALID_PARAMETER);
            return false;
        }
        s_globalHandleTable.getRwLock()->unlockExclusive();
        return true;
    }
};

static void FreeFileMapObj(void *ptr)
{
    FileMapObject *fmObj = (FileMapObject *)ptr;
    delete fmObj;
}

static HANDLE NewFmHandle(FileMapObject *ptr)
{
    return new _Handle(FILEMAP_OBJ, ptr, FreeFileMapObj);
}

static HANDLE OpenExistObject(LPCSTR name, int type)
{
    HANDLE ret = 0;
    s_globalHandleTable.getRwLock()->lockExclusive();
    int idx = s_globalHandleTable.findExistedHandleDataIndex(name, type);
    if (idx != -1)
    {
        switch (type)
        {
        case HNamedEvent:
        {
            NamedEventObj *new_obj = new NamedEventObj();
            new_obj->init2(idx);
            ret = NewSynHandle(new_obj);
        }
        break;
        case HNamedSemaphore:
        {
            NamedSemaphoreObj *new_obj = new NamedSemaphoreObj();
            new_obj->init2(idx);
            ret = NewSynHandle(new_obj);
        }
        break;
        case HNamedMutex:
        {
            NamedMutexObj *new_obj = new NamedMutexObj();
            new_obj->init2(idx);
            ret = NewSynHandle(new_obj);
        }
        break;
        case HNamedTimer:
        {
            NamedTimerObj *new_obj = new NamedTimerObj();
            new_obj->init2(idx);
            ret = NewSynHandle(new_obj);
        }
        break;
        case HFileMap:
        {
            FileMapObject *new_obj = new FileMapObject();
            new_obj->init2(idx);
            ret = NewFmHandle(new_obj);
        }
        break;
        }
        SetLastError(ERROR_ALREADY_EXISTS);
    }
    else
    {
        // Normal "no such object" (e.g. Create*'s internal existence probe
        // for a fresh name) must stay silent. But since
        // findExistedHandleDataIndex now scans every slot, a miss can only
        // mean the entry is genuinely absent - dump the table state if that
        // state looks anomalous (stale entry under the same name with a
        // different type, or a used counter that still disagrees with the
        // slot bytes), so leak.log pinpoints the corruption if it recurs.
        uint32_t actual = 0;
        int sameNameOtherType = -1;
        HandleData *data = s_globalHandleTable.getHandleData(0);
        uint32_t maxObj = s_globalHandleTable.getHeader()->totalSize;
        for (uint32_t i = 0; i < maxObj; i++, data++)
        {
            if (data->type != HUnknown)
            {
                actual++;
                if (sameNameOtherType == -1 && strcmp(data->szNick, name) == 0)
                    sameNameOtherType = (int)i;
            }
        }
        if (s_globalHandleTable.getTableUsed() != actual || sameNameOtherType != -1)
        {
            printf("[swinx] OpenExistObject: '%s' (type %d) not found; "
                   "used=%u actual=%u sameNameOtherType=%d\n",
                   name, type, s_globalHandleTable.getTableUsed(), actual, sameNameOtherType);
        }
        SetLastError(ERROR_INVALID_PARAMETER);
    }
    s_globalHandleTable.getRwLock()->unlockExclusive();
    return ret;
}

HANDLE WINAPI CreateSemaphoreA(LPSECURITY_ATTRIBUTES lpSemaphoreAttributes __attribute__((unused)), LONG lInitialCount, LONG lMaximumCount, LPCSTR name)
{
    _SynHandle *ret = 0;
    if (name)
    {
        if (HANDLE exist = OpenExistObject(name, HNamedSemaphore))
        {
            return exist;
        }
        NamedWaitbleObj *obj = new NamedSemaphoreObj;
        ret = obj;
    }
    else
    {
        ret = new NoNameSemaphoreObj;
    }
    SemaphoreData data = { lInitialCount, lMaximumCount };
    if (!ret->init(name, &data))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        FreeSynObj(ret);
        return 0;
    }
    return NewSynHandle(ret);
}

HANDLE WINAPI CreateSemaphoreW(LPSECURITY_ATTRIBUTES lpSemaphoreAttributes, LONG lInitialCount, LONG lMaximumCount, LPCWSTR lpName)
{
    if (!lpName)
        return CreateSemaphoreA(lpSemaphoreAttributes, lInitialCount, lMaximumCount, nullptr);
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return CreateSemaphoreA(lpSemaphoreAttributes, lInitialCount, lMaximumCount, szName);
}

HANDLE WINAPI OpenSemaphoreA(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCSTR lpName)
{
    return OpenExistObject(lpName, HNamedSemaphore);
}

HANDLE WINAPI OpenSemaphoreW(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCWSTR lpName)
{
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return OpenExistObject(szName, HNamedSemaphore);
}

BOOL WINAPI ReleaseSemaphore(HANDLE h, LONG lReleaseCount, LPLONG lpPreviousCount)
{
    _SynHandle *hSemaphore = GetSynHandle(h);
    if (!hSemaphore)
        return FALSE;
    if ((hSemaphore->type != HSemaphore && hSemaphore->type != HNamedSemaphore) || lReleaseCount <= 0)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    hSemaphore->lock();
    SemaphoreData *pData = (SemaphoreData *)hSemaphore->getData();
    if (lReleaseCount > pData->maxSignal - pData->sigCount)
    {
        hSemaphore->unlock();
        return FALSE;
    }
    if (lpPreviousCount)
    {
        *lpPreviousCount = pData->sigCount;
    }
    for (LONG i = 0; i < lReleaseCount; i++)
    {
        hSemaphore->writeSignal();
    }
    pData->sigCount += lReleaseCount;
    hSemaphore->unlock();
    return TRUE;
}

HANDLE WINAPI OpenEventA(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCSTR lpName)
{
    return OpenExistObject(lpName, HNamedEvent);
}

HANDLE WINAPI OpenEventW(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCWSTR lpName)
{
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return OpenExistObject(szName, HNamedEvent);
}

HANDLE WINAPI CreateEventA(LPSECURITY_ATTRIBUTES lpEventAttributes __attribute__((unused)), BOOL bManualReset, BOOL bInitialState, LPCSTR lpName)
{
    _SynHandle *ret = 0;
    if (lpName)
    {
        if (HANDLE ret = OpenExistObject(lpName, HNamedEvent))
        {
            return ret;
        }
        ret = new NamedEventObj;
    }
    else
    {
        ret = new NoNameEventObj;
    }

    EventData data = { bManualReset };
    if (!ret->init(lpName, &data))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        FreeSynObj(ret);
        return 0;
    }
    if (bInitialState)
    {
        ret->writeSignal();
    }
    return NewSynHandle(ret);
}

HANDLE WINAPI CreateEventW(LPSECURITY_ATTRIBUTES lpEventAttributes, BOOL bManualReset, BOOL bInitialState, LPCWSTR lpName)
{
    if (!lpName)
        return CreateEventA(lpEventAttributes, bManualReset, bInitialState, nullptr);
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return CreateEventA(lpEventAttributes, bManualReset, bInitialState, szName);
}

HANDLE WINAPI CreateMutexA(LPSECURITY_ATTRIBUTES lpMutexAttributes __attribute__((unused)), BOOL bInitialOwner, LPCSTR lpName)
{
    _SynHandle *ret = 0;
    if (lpName)
    {
        if (HANDLE ret = OpenExistObject(lpName, HNamedMutex))
        {
            return ret;
        }
        ret = new NamedMutexObj;
    }
    else
    {
        ret = new NoNameMutexObj;
    }

    // Windows：bInitialOwner 时新句柄归当前线程所有，递归计数为 1，且对象处于
    // 未信号状态（不投递 token）。
    MutexData data = { 0, 0, 0, 0 };
    if (bInitialOwner)
    {
        data.tid_owner = GetCurrentThreadId();
        data.recursion = 1;
        data.pid_owner = GetCurrentProcessId();
        data.owner_liveness = (UINT_PTR)currentThreadLiveness();
    }
    if (!ret->init(lpName, &data))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        FreeSynObj(ret);
        return 0;
    }
    // a mutex in released state is signaled: put the initial token into the
    // pipe so WaitForSingleObject can acquire it (same as SemaphoreOp::init).
    if (!bInitialOwner)
    {
        ret->writeSignal();
    }
    return NewSynHandle(ret);
}

HANDLE WINAPI CreateMutexW(LPSECURITY_ATTRIBUTES lpMutexAttributes, BOOL bInitialOwner, LPCWSTR lpName)
{
    if (!lpName)
        return CreateMutexA(lpMutexAttributes, bInitialOwner, nullptr);
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return CreateMutexA(lpMutexAttributes, bInitialOwner, szName);
}

BOOL WINAPI ReleaseMutex(HANDLE h)
{
    _SynHandle *hMutex = GetSynHandle(h);
    if (!hMutex)
        return FALSE;
    if (hMutex->type != HMutex && hMutex->type != HNamedMutex)
        return FALSE;
    MutexData *data = (MutexData *)hMutex->getData();
    // 所有权判定必须同时看进程：pthread_self() 的值在不同进程里会重复
    // （命名互斥量跨进程共享同一槽位），只比线程 ID 会认错持有者。
    if (data->tid_owner != GetCurrentThreadId() || data->pid_owner != GetCurrentProcessId())
        return FALSE;

    // 递归计数递减、清所有者、投递"已释放"信号，三步在同一临界区内完成，
    // 避免等待线程在信号已投递、所有者还没清空之间抢到半成品状态。
    hMutex->lock();
    data = (MutexData *)hMutex->getData();
    if (data->tid_owner != GetCurrentThreadId() || data->pid_owner != GetCurrentProcessId() || data->recursion <= 0)
    {
        hMutex->unlock();
        return FALSE;
    }
    if (--data->recursion > 0)
    {
        // 同一线程还持有着，Windows 语义下这次 Release 只是把计数减一
        hMutex->unlock();
        return TRUE;
    }
    data->recursion = 0;
    data->tid_owner = 0;
    data->pid_owner = 0;
    data->owner_liveness = 0;
    BOOL bRet = hMutex->writeSignal();
    hMutex->unlock();
    return bRet;
}

HANDLE WINAPI OpenMutexA(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCSTR lpName)
{
    return OpenExistObject(lpName, HNamedMutex);
}

HANDLE WINAPI OpenMutexW(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCWSTR lpName)
{
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return OpenExistObject(szName, HNamedMutex);
}

BOOL WINAPI ResetEvent(HANDLE h)
{
    _SynHandle *hEvent = GetSynHandle(h);
    if (!hEvent)
        return FALSE;
    if (hEvent->getType() != HEvent && hEvent->getType() != HNamedEvent)
        return FALSE;
    int signals = 0;
    while (hEvent->readSignal())
        signals++;
    return TRUE;
}

BOOL WINAPI SetEvent(HANDLE h)
{
    _SynHandle *hEvent = GetSynHandle(h);
    if (!hEvent)
        return FALSE;

    if (hEvent->type == HEvent || hEvent->type == HNamedEvent)
    {
        hEvent->writeSignal();
        return TRUE;
    }
    return FALSE;
}

static int selectfds(int *fds, int nCount, DWORD timeoutMs, bool *states)
{
    // select() is NEVER restarted automatically after a signal handler
    // returns, even when the handler is installed with SA_RESTART
    // (see signal(7)). Thread suspend/resume parks threads inside a signal
    // handler (sysapi.cpp), so EINTR is a normal occurrence here: retry
    // until the deadline instead of failing the whole wait.
    uint64_t deadline = (timeoutMs == INFINITE) ? 0 : GetTickCount64() + timeoutMs;

    fd_set read_fds;
    int ret = 0;
    for (;;)
    {
        // rebuild the wait set on every attempt: select() may scribble on it
        FD_ZERO(&read_fds);
        int max_fd = -1;
        for (int i = 0; i < nCount; i++)
        {
            if ((fds[i] != -1) && (!states || !states[i]))
            {
                FD_SET(fds[i], &read_fds);
                max_fd = std::max(max_fd, fds[i]);
            }
        }

        if (timeoutMs == INFINITE)
            ret = select(max_fd + 1, &read_fds, NULL, NULL, NULL);
        else
        {
            timeval val;
            val.tv_sec = timeoutMs / 1000;
            val.tv_usec = (timeoutMs % 1000) * 1000;
            ret = select(max_fd + 1, &read_fds, NULL, NULL, &val);
        }

        if (ret < 0 && errno == EINTR)
        {
            if (timeoutMs == INFINITE)
                continue;
            uint64_t now = GetTickCount64();
            if (now >= deadline)
            {
                ret = 0;
                break;
            }
            timeoutMs = (DWORD)(deadline - now);
            continue;
        }
        break;
    }

    if (ret > 0 && states)
    {
        for (int i = 0; i < nCount; i++)
        {
            if (!states[i] && fds[i] != -1)
            {
                states[i] = FD_ISSET(fds[i], &read_fds);
            }
        }
    }
    return ret;
}

DWORD WINAPI WaitForSingleObject(HANDLE hHandle, DWORD dwMilliseconds)
{
    int fd = -1;
    s_globalHandleTable.getRwLock()->lockShared();
    HANDLE hTmp = AddHandleRef(hHandle);
    _SynHandle *synObj = GetSynHandle(hHandle);
    fd = synObj->getReadFd();
    s_globalHandleTable.getRwLock()->unlockShared();
    if (fd == -1)
    {
        CloseHandle(hTmp);
        return WAIT_ABANDONED;
    }
    // Windows：等待一个已由本线程持有的互斥量立即成功，并递增递归计数；
    // 它没有信号字节可等（管道里是空的），必须在 select 之前处理。
    if (synObj->tryAcquireReentrant())
    {
        CloseHandle(hTmp);
        return WAIT_OBJECT_0;
    }
    {
        const uint64_t ts1 = GetTickCount64();
        DWORD dwRemain = dwMilliseconds;
        for (;;)
        {
            // 被遗弃的互斥量不会投递任何信号（持有者没走 ReleaseMutex，直接没了），
            // 只能主动探活：谁先发现谁接管，并照 Windows 返回 WAIT_ABANDONED。
            if (synObj->tryAcquireAbandoned())
            {
                CloseHandle(hTmp);
                return WAIT_ABANDONED;
            }

            // 有持有者的互斥量才切片轮询；其它对象（事件/信号量/定时器/file map）
            // 的信号是投递式的，等不到就是真等不到，照原样阻塞。
            DWORD dwSlice = dwRemain;
            if (synObj->isAbandonable() && (dwSlice == INFINITE || dwSlice > kAbandonPollMs))
                dwSlice = kAbandonPollMs;

            int ret = selectfds(&fd, 1, dwSlice, nullptr);
            if (ret < 0)
            {
                CloseHandle(hTmp);
                return WAIT_ABANDONED;
            }
            if (ret > 0 && synObj->onWaitDone())
            {
                CloseHandle(hTmp);
                return WAIT_OBJECT_0;
            }
            // ret == 0 只是这一片到期（可能只是遗弃轮询的切片），
            // ret > 0 但没取到信号说明被别的等待者抢走了，两者都要看总时限。
            if (dwRemain != INFINITE)
            {
                uint64_t ts2 = GetTickCount64();
                if (ts2 - ts1 >= dwRemain)
                {
                    CloseHandle(hTmp);
                    return WAIT_TIMEOUT;
                }
                dwRemain = dwMilliseconds - (DWORD)(ts2 - ts1);
            }
        }
    }
}

DWORD WINAPI WaitForSingleObjectEx(HANDLE hHandle, DWORD dwMilliseconds, BOOL bAlertable)
{
    // bAlertable 只影响"等待期间能否被 APC / I/O 完成回调打断"。POSIX 上
    // swinx 没有 APC 队列，等待本来就不会被这类回调插入，所以忽略它得到的
    // 行为与 bAlertable=FALSE 完全一致 —— 而这个参数在 WebKit 里恒传 FALSE。
    (void)bAlertable;
    return WaitForSingleObject(hHandle, dwMilliseconds);
}

/* ------------------------------------------------------------ 旧式线程池等待
 *
 * Windows 把 RegisterWaitForSingleObject 归在"旧式线程池"里：用一个池线程
 * 等句柄，等到就调回调。swinx 没有线程池，这里给每个注册项开一根等待线程 ——
 * 注册次数在这个项目里是个位数（WebKit 只用它等一次网络地址变化），
 * 按项开线程比自建一个线程池更少代码、也更容易解释清楚生命周期。
 *
 * 回调参数语义照 Win32：第二个参数 TimerOrWaitFired 为 TRUE 表示等超时，
 * 为 FALSE 表示句柄被信号。带 WT_EXECUTEONLYONCE 时回调一次就结束等待。
 */

namespace
{

struct WaitItem
{
    HANDLE object;
    WAITORTIMERCALLBACK callback;
    PVOID context;
    DWORD milliseconds;
    ULONG flags;
    std::atomic<bool> stop;
    std::thread worker;

    WaitItem()
        : object(0)
        , callback(0)
        , context(0)
        , milliseconds(INFINITE)
        , flags(0)
        , stop(false)
    {
    }
};

void DestroyWaitItem(void *ptr)
{
    WaitItem *item = (WaitItem *)ptr;
    item->stop = true;
    if (item->worker.joinable())
    {
        // 从回调内部 UnregisterWait 时不能 join 自己，只能放手让它退出。
        if (item->worker.get_id() == std::this_thread::get_id())
            item->worker.detach();
        else
            item->worker.join();
    }
    delete item;
}

void RunWaitItem(WaitItem *item)
{
    for (;;)
    {
        if (item->stop)
            return;

        DWORD rc = WaitForSingleObject(item->object, item->milliseconds);
        if (rc == WAIT_TIMEOUT)
            item->callback(item->context, TRUE);
        else if (rc == WAIT_OBJECT_0)
            item->callback(item->context, FALSE);
        else
            return; // WAIT_ABANDONED / 句柄失效：Win32 同样不再回调

        if (item->flags & WT_EXECUTEONLYONCE)
            return;
    }
}

} // namespace

BOOL WINAPI RegisterWaitForSingleObject(PHANDLE phNewWaitObject, HANDLE hObject,
                                        WAITORTIMERCALLBACK Callback, PVOID Context,
                                        ULONG dwMilliseconds, ULONG dwFlags)
{
    if (!phNewWaitObject || !hObject || !Callback)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }

    WaitItem *item = new WaitItem;
    item->object = hObject;
    item->callback = Callback;
    item->context = Context;
    item->milliseconds = dwMilliseconds;
    item->flags = dwFlags;

    HANDLE handle = InitHandle(WAIT_OBJ, item, DestroyWaitItem);
    if (!handle)
    {
        delete item;
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return FALSE;
    }

    *phNewWaitObject = handle;
    item->worker = std::thread(RunWaitItem, item);
    return TRUE;
}

BOOL WINAPI UnregisterWaitEx(HANDLE WaitHandle, HANDLE CompletionEvent)
{
    if (!WaitHandle || AsHandle(WaitHandle)->type != WAIT_OBJ)
    {
        SetLastError(ERROR_INVALID_HANDLE);
        return FALSE;
    }

    // CloseHandle 会走到 DestroyWaitItem：停掉等待线程、等在途回调结束后释放。
    CloseHandle(WaitHandle);

    // Win32 的语义是"回调都跑完了才 signal"，所以顺序不能反过来。
    if (CompletionEvent && CompletionEvent != INVALID_HANDLE_VALUE)
        SetEvent(CompletionEvent);

    return TRUE;
}

BOOL WINAPI UnregisterWait(HANDLE WaitHandle)
{
    return UnregisterWaitEx(WaitHandle, NULL);
}

DWORD WINAPI WaitForMultipleObjects(DWORD nCount, const HANDLE *lpHandles, BOOL bWaitAll, DWORD dwMilliseconds)
{
    if (nCount > MAXIMUM_WAIT_OBJECTS)
        return 0;
    int fd[MAXIMUM_WAIT_OBJECTS] = { 0 };
    bool states[MAXIMUM_WAIT_OBJECTS] = { false };
    bool owned[MAXIMUM_WAIT_OBJECTS] = { false };   // 已由本线程持有的互斥量
    bool counted[MAXIMUM_WAIT_OBJECTS] = { false }; // 递归计数已在本次调用中递增
    HANDLE tmpHandles[MAXIMUM_WAIT_OBJECTS] = { 0 };
    s_globalHandleTable.getRwLock()->lockShared();
    for (DWORD i = 0; i < nCount; i++)
    {
        if (lpHandles[i] != INVALID_HANDLE_VALUE)
        {
            tmpHandles[i] = AddHandleRef(lpHandles[i]);
            _SynHandle *e = GetSynHandle(tmpHandles[i]);
            fd[i] = e->getReadFd();
            // Windows：等待自己已持有的互斥量立即成功。它已处于"被持有"状态，
            // 管道里没有 token，必须从 select 集合里摘掉并直接标记为满足；
            // 递归计数在本次调用确实拿到它时才递增（见下方 counted），
            // 避免 wait-any 里没被选中也凭空加了一层。
            if (e->isOwnedByCurrentThread())
            {
                owned[i] = true;
                states[i] = true;
                fd[i] = -1;
            }
        }
        else
        {
            fd[i] = -1;
            states[i] = true;
            tmpHandles[i] = INVALID_HANDLE_VALUE;
        }
    }
    s_globalHandleTable.getRwLock()->unlockShared();

start_wait:
    DWORD dwToInit = dwMilliseconds;
    uint64_t ts1_all = GetTickCount64();
    DWORD nRet = 0;
    bool bAbandoned = false;
    for (;;)
    {
        // Win32 是"按索引扫描对象状态"：哪个下标先满足就返回哪个，被遗弃的互斥量
        // 也算满足。所以先做一次零时延探测 —— 已经有信号的对象必须优先于后面
        // 下标上的遗弃对象被选中，只查遗弃会让 WAIT_OBJECT_0 + i 变成
        // WAIT_ABANDONED_0 + j。
        // 探测写进 states 的副本：selectfds 会把"已就绪"写回 states，真写回去
        // 就等于把该对象标记成已满足、从后面的等待集合里摘掉，于是真正的等待
        // 只能耗完整个时限再由收尾逻辑补回结果。
        bool bAnyReady = false;
        {
            bool probeStates[MAXIMUM_WAIT_OBJECTS];
            memcpy(probeStates, states, sizeof(states));
            int nReady = selectfds(fd, nCount, 0, probeStates);
            if (nReady < 0)
            {
                nRet = WAIT_ABANDONED;
                break; // error
            }
            bAnyReady = nReady > 0;
        }

        if (!bAnyReady)
        {
            // 没有就绪对象时才查遗弃：被遗弃的互斥量不会投递信号，光等只能等到超时。
            // wait-any 返回 WAIT_ABANDONED_0 + i，wait-all 返回 WAIT_ABANDONED_0。
            DWORD iAbandoned = (DWORD)-1;
            for (DWORD i = 0; i < nCount; i++)
            {
                if (tmpHandles[i] == INVALID_HANDLE_VALUE || owned[i])
                    continue;
                _SynHandle *e = GetSynHandle(tmpHandles[i]);
                if (e && e->tryAcquireAbandoned())
                {
                    iAbandoned = i;
                    break;
                }
            }
            if (iAbandoned != (DWORD)-1)
            {
                nRet = bWaitAll ? (DWORD)WAIT_ABANDONED_0 : (DWORD)(WAIT_ABANDONED_0 + iAbandoned);
                bAbandoned = true;
                break;
            }
        }

        // 集合里只要有一个"已被占用"的互斥量，就按 kAbandonPollMs 切片，好让持有者
        // 消失后能及时醒来；没有这种对象时照旧一次等到时限。
        DWORD dwSlice = dwMilliseconds;
        if (dwSlice == INFINITE || dwSlice > kAbandonPollMs)
        {
            bool bPoll = false;
            for (DWORD i = 0; i < nCount && !bPoll; i++)
            {
                if (tmpHandles[i] == INVALID_HANDLE_VALUE || owned[i])
                    continue;
                _SynHandle *e = GetSynHandle(tmpHandles[i]);
                if (e && e->isAbandonable())
                    bPoll = true;
            }
            if (bPoll)
                dwSlice = kAbandonPollMs;
        }

        int nSelected = selectfds(fd, nCount, dwSlice, states);
        if (nSelected < 0)
        {
            nRet = WAIT_ABANDONED;
            break; // error
        }
        if (nSelected == 0)
        {
            // 切片到期不等于总超时：还有剩余时间就回去重查一次遗弃。
            // INFINITE 等待在这条路上会一直按 kAbandonPollMs 轮询。
            if (dwMilliseconds == INFINITE)
                continue;
            uint64_t tsNow = GetTickCount64();
            if (tsNow - ts1_all >= dwToInit)
            {
                nRet = WAIT_TIMEOUT;
                break;
            }
            dwMilliseconds = dwToInit - (DWORD)(tsNow - ts1_all);
            continue;
        }
        if (!bWaitAll)
        {
            for (DWORD i = 0; i < nCount; i++)
            {
                if (states[i])
                {
                    nRet = WAIT_OBJECT_0 + i;
                    break;
                }
            }
            break;
        }
        else
        {
            // wait for all objects.
            bool bAllReady = true;
            for (DWORD i = 0; i < nCount; i++)
            {
                if (!states[i])
                {
                    bAllReady = false;
                    break;
                }
            }
            if (bAllReady)
            {
                nRet = WAIT_OBJECT_0;
                break;
            }
            if (dwMilliseconds != INFINITE)
            {
                uint64_t ts2 = GetTickCount64();
                if (ts2 - ts1_all >= dwToInit)
                {
                    nRet = WAIT_TIMEOUT;
                    break;
                }
                dwMilliseconds = dwToInit - (DWORD)(ts2 - ts1_all);
            }
        }
    }
    if (nRet >= WAIT_OBJECT_0 && !bAbandoned)
    {
        // check for state again
        bool bValid = true;
        if (!bWaitAll)
        {
            // A wait-any call consumes only its selected object; leave every
            // other signaled object available to the next wait.
            bValid = false;
            for (DWORD i = 0; i < nCount; i++)
            {
                if (!states[i])
                    continue;
                bool bGot = false;
                if (tmpHandles[i] == INVALID_HANDLE_VALUE)
                    bGot = true;
                else
                {
                    _SynHandle *e = GetSynHandle(tmpHandles[i]);
                    // 已持有的互斥量：这一次调用才真正"拿到"它，递归计数 +1
                    if (owned[i])
                    {
                        bGot = e->tryAcquireReentrant();
                        counted[i] = bGot;
                    }
                    else
                        bGot = e->onWaitDone();
                }
                if (bGot)
                {
                    nRet = WAIT_OBJECT_0 + i;
                    bValid = true;
                    break;
                }
                states[i] = false;
            }
        }
        else
        {
            for (DWORD i = 0; i < nCount; i++)
            {
                if (!states[i] || tmpHandles[i] == INVALID_HANDLE_VALUE)
                    continue;
                _SynHandle *e = GetSynHandle(tmpHandles[i]);
                if (owned[i])
                {
                    // 递归计数每次调用只加一次；重试循环里视为已经满足
                    if (!counted[i])
                        counted[i] = e->tryAcquireReentrant();
                    continue;
                }
                if (!e->onWaitDone())
                {
                    states[i] = false; // reset to false
                    bValid = false;
                    break;
                }
            }
        }
        if (!bValid)
        {
            uint64_t ts2_all = GetTickCount64();
            if (dwToInit != INFINITE)
            {
                if (ts2_all - ts1_all > dwToInit)
                {
                    nRet = WAIT_TIMEOUT;
                }
                else
                {
                    dwMilliseconds = dwToInit - (ts2_all - ts1_all);
                }
            }
            if (nRet != WAIT_TIMEOUT)
                goto start_wait;
        }
        else if (bWaitAll)
        {
            // 所有对象都已满足，但主循环可能因为"没有可 select 的 fd"
            // （例如全部是已持有的互斥量）而先走了超时分支，这里补上成功码；
            // 只有全部 states 为真才补，否则保留原来的超时/错误码。
            bool bAll = true;
            for (DWORD i = 0; i < nCount; i++)
            {
                if (!states[i])
                {
                    bAll = false;
                    break;
                }
            }
            if (bAll)
                nRet = WAIT_OBJECT_0;
        }
    }

    for (DWORD i = 0; i < nCount; i++)
    {
        CloseHandle(tmpHandles[i]);
    }

    return nRet;
}

HANDLE OpenFileMappingA(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCSTR lpName)
{
    return OpenExistObject(lpName, HFileMap);
}

HANDLE OpenFileMappingW(DWORD dwDesiredAccess, BOOL bInheritHandle, LPCWSTR lpName)
{
    char szPath[MAX_PATH];
    if (0 == WideCharToMultiByte(CP_UTF8, 0, lpName, -1, szPath, MAX_PATH, nullptr, nullptr))
        return NULL;
    return OpenFileMappingA(dwDesiredAccess, bInheritHandle, szPath);
}

HANDLE CreateFileMappingA(HANDLE hFile, LPSECURITY_ATTRIBUTES lpAttributes __attribute__((unused)), DWORD flProtect, DWORD dwMaximumSizeHigh, DWORD dwMaximumSizeLow, LPCSTR lpName)
{
    if (hFile != INVALID_HANDLE_VALUE)
    {
        int fd = _open_osfhandle(hFile, 0);
        if (fd == -1)
        {
            SetLastError(ERROR_INVALID_PARAMETER);
            return INVALID_HANDLE_VALUE;
        }
        LARGE_INTEGER fsize = {};
        GetFileSizeEx(hFile, &fsize);
        if (dwMaximumSizeHigh != 0 || dwMaximumSizeLow != 0)
        {
            if (fsize.LowPart != dwMaximumSizeLow || (DWORD)fsize.HighPart != dwMaximumSizeHigh)
            {
                fsize.LowPart = dwMaximumSizeLow;
                fsize.HighPart = dwMaximumSizeHigh;
                if (SetFilePointerEx(hFile, fsize, NULL, SEEK_SET) || SetEndOfFile(hFile))
                {
                    return INVALID_HANDLE_VALUE;
                }
            }
        }
        // create file map from fd.
        FileMapObject *fmObj = new FileMapObject();
        FileMapData fmData;
        fmData.uFlags = flProtect;
        fmData.mappedSize.QuadPart = 0;
        fmData.offset.QuadPart = 0;
        fmData.size = fsize;
        fmObj->init3(fd, fmData);
        return NewFmHandle(fmObj);
    }
    FileMapData fmData;
    fmData.uFlags = flProtect;
    fmData.mappedSize.QuadPart = 0;
    fmData.offset.QuadPart = 0;
    fmData.size.HighPart = dwMaximumSizeHigh;
    fmData.size.LowPart = dwMaximumSizeLow;
    std::string name(lpName ? lpName : "");
    if (name.empty())
    {
        // generate random name.
        suid_t id;
        IpcMsg::gen_suid(&id);
        char szBuf[25];
        IpcMsg::suid2string(id, szBuf);
        name += "/random_share_map_";
        name += szBuf;
    }
    FileMapObject *fmObj = new FileMapObject();
    if (!fmObj->init(name.c_str(), &fmData))
    {
        delete fmObj;
        return INVALID_HANDLE_VALUE;
    }
    return NewFmHandle(fmObj);
}

HANDLE WINAPI CreateFileMappingW(HANDLE hFile, LPSECURITY_ATTRIBUTES lpAttributes, DWORD flProtect, DWORD dwMaximumSizeHigh, DWORD dwMaximumSizeLow, LPCWSTR lpName)
{
    if (!lpName)
    {
        return CreateFileMappingA(hFile, lpAttributes, flProtect, dwMaximumSizeHigh, dwMaximumSizeLow, nullptr);
    }
    char szPath[MAX_PATH];
    if (0 == WideCharToMultiByte(CP_UTF8, 0, lpName, -1, szPath, MAX_PATH, nullptr, nullptr))
        return NULL;
    return CreateFileMappingA(hFile, lpAttributes, flProtect, dwMaximumSizeHigh, dwMaximumSizeLow, szPath);
}

class MapViewMgr {
  public:
    MapViewMgr()
    {
    }

    ~MapViewMgr()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        for (auto it : m_fmviewMap)
        {
            CloseHandle(it.second);
        }
        m_fmviewMap.clear();
    }

    void addMapView(const void *ptr, HANDLE handle)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        m_fmviewMap.insert(std::make_pair(ptr, handle));
        AddHandleRef(handle);
    }

    HANDLE getViewHandle(const void *ptr)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        auto it = m_fmviewMap.find(ptr);
        if (it == m_fmviewMap.end())
            return INVALID_HANDLE_VALUE;
        return it->second;
    }

    void removeMapView(const void *ptr)
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        auto it = m_fmviewMap.find(ptr);
        if (it == m_fmviewMap.end())
            return;
        CloseHandle(it->second);
        m_fmviewMap.erase(it);
    }

  protected:
    std::mutex m_mutex;
    std::map<const void *, HANDLE> m_fmviewMap;
};

static MapViewMgr s_mapViewMgr;

LPVOID WINAPI MapViewOfFile(HANDLE hFileMappingObject, DWORD dwDesiredAccess, DWORD dwFileOffsetHigh, DWORD dwFileOffsetLow, size_t dwNumberOfBytesToMap)
{
    _Handle *handle = AsHandle(hFileMappingObject);
    if (handle->type != FILEMAP_OBJ)
        return nullptr;
    LPVOID ret = nullptr;
    FileMapObject *fmObj = (FileMapObject *)handle->ptr;
    fmObj->lock();
    FileMapData &fmData = fmObj->handleData()->data.fmData;
    LARGE_INTEGER offset;
    offset.HighPart = dwFileOffsetHigh;
    offset.LowPart = dwFileOffsetLow;
    int flag = 0;
    if ((LONGLONG)(offset.QuadPart + dwNumberOfBytesToMap) > fmData.size.QuadPart)
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        goto end;
    }
    assert(fmObj->fd != -1);
    if (dwDesiredAccess & FILE_MAP_READ)
        flag |= PROT_READ;
    if (dwDesiredAccess & FILE_MAP_WRITE)
        flag |= PROT_WRITE;
    if (dwDesiredAccess & FILE_MAP_EXECUTE)
        flag |= PROT_EXEC;
    if (dwNumberOfBytesToMap == 0)
        dwNumberOfBytesToMap = fmData.size.QuadPart - offset.QuadPart;
    ret = mmap(nullptr, dwNumberOfBytesToMap, flag, MAP_SHARED, fmObj->fd, offset.QuadPart);
    if (ret != MAP_FAILED)
    {
        fmData.offset = offset;
        fmData.mappedSize.QuadPart = dwNumberOfBytesToMap;
        s_mapViewMgr.addMapView(ret, hFileMappingObject);
    }
    fmObj->ptr = ret;
end:
    fmObj->unlock();
    return ret;
}

BOOL WINAPI UnmapViewOfFile(LPCVOID lpBaseAddress)
{
    if (lpBaseAddress == nullptr)
        return FALSE;
    HANDLE hMemMap = s_mapViewMgr.getViewHandle(lpBaseAddress);
    if (hMemMap == INVALID_HANDLE_VALUE)
        return FALSE;
    FileMapObject *fmObj = (FileMapObject *)AsHandle(hMemMap)->ptr;
    fmObj->lock();
    assert(fmObj->ptr == lpBaseAddress);
    FileMapData &fmData = fmObj->handleData()->data.fmData;
    munmap(fmObj->ptr, fmData.mappedSize.QuadPart);
    fmObj->ptr = nullptr;
    fmData.mappedSize.QuadPart = 0;
    fmObj->unlock();
    s_mapViewMgr.removeMapView(lpBaseAddress);
    return TRUE;
}

BOOL GetHandleName(HANDLE h, char szName[1001])
{
    _SynHandle *pData = GetSynHandle(h);
    if (!pData)
        return FALSE;
    int index = -1;
    if (pData->type == HNamedEvent)
    {
        NamedEventObj *pEvent = (NamedEventObj *)pData;
        index = pEvent->index;
    }
    else if (pData->type == HNamedMutex)
    {
        NamedMutexObj *pMutex = (NamedMutexObj *)pData;
        index = pMutex->index;
    }
    else if (pData->type == HNamedSemaphore)
    {
        NamedSemaphoreObj *pSemaphore = (NamedSemaphoreObj *)pData;
        index = pSemaphore->index;
    }
    if (index == -1)
    {
        return FALSE;
    }
    s_globalHandleTable.getRwLock()->lockShared();
    HandleData *pHandleData = s_globalHandleTable.getHandleData(index);
    strcpy(szName, pHandleData->szNick);
    s_globalHandleTable.getRwLock()->unlockShared();
    return TRUE;
}

HANDLE WINAPI OpenWaitableTimerA(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCSTR lpTimerName)
{
    return OpenExistObject(lpTimerName, HNamedTimer);
}

HANDLE WINAPI OpenWaitableTimerW(DWORD dwDesiredAccess __attribute__((unused)), BOOL bInheritHandle __attribute__((unused)), LPCWSTR lpTimerName)
{
    char szName[MAX_PATH] = { 0 };
    if (0 == WideCharToMultiByte(CP_ACP, 0, lpTimerName, -1, szName, MAX_PATH, nullptr, nullptr))
        return 0;
    return OpenExistObject(szName, HNamedTimer);
}
