
#ifndef _SYN_HANDLE_H_
#define _SYN_HANDLE_H_
#include <sfr_config.h>
#include <mutex>
#include "handle.h"
#include "log.h"

enum
{
    HUnknown = 0,
    HEvent = 1,
    HNamedEvent,
    HSemaphore,
    HNamedSemaphore,
    HMutex,
    HNamedMutex,
    HFileMap,
    HFdHandle,
    HNotifyHandle,
    HThread,
    HTimer,
    HNamedTimer,
};

struct _SynHandle
{
    int type;
    _SynHandle()
        : type(HUnknown)
    {
    }
    virtual ~_SynHandle()
    {
    }

    virtual int getType() const
    {
        return type;
    }
    virtual LPCSTR getName() const = 0;
    virtual bool init(LPCSTR pszName, void *initData) = 0;
    virtual int getReadFd() = 0;
    virtual int getWriteFd() = 0;
    virtual bool onWaitDone()
    {
        return true;
    }
    // ------------------------------------------------------------------
    // 以下 4 个方法只服务于互斥量（HMutex / HNamedMutex）。事件、信号量、
    // 定时器、文件映射、fd、线程等类型直接继承这里的 false 默认值，不参与
    // 任何逻辑。实现位于 sysobjs.cpp 的 MutexOp<T>，由 NoNameMutex /
    // NamedMutex 两个 typedef 实例化。
    //
    // 留在基类而不是下沉到具体类的原因：WaitForSingleObject /
    // WaitForMultipleObjects 手里只有 _SynHandle*，要触达互斥量的所有权、
    // 递归与遗弃语义就必须在基类留虚接口。下沉需要在 8 处调用点按 getType()
    // 判定后向下转型（互斥量有两个模板实例，dynamic_cast 在等待热路径上更
    // 不划算）。CRITICAL_SECTION 承载不了这些语义 —— 它是 std::recursive_mutex
    // 的包装，与句柄互斥量没有共享状态，等待路径也不经过它。
    // ------------------------------------------------------------------
    // 互斥量专用：当前线程是否已持有该对象（Windows 的 tid_owner == 自己）。
    // 其它对象类型恒为 false。
    virtual bool isOwnedByCurrentThread()
    {
        return false;
    }
    // 互斥量专用：已持有时按 Windows 语义把递归计数 +1 并立即"获取成功"；
    // 未持有返回 false，让调用方走正常的等待/信号流程。
    virtual bool tryAcquireReentrant()
    {
        return false;
    }
    // 互斥量专用：当前是否处于"已被某持有者占用"的状态。只有这个状态需要
    // 检查遗弃 —— 空闲的互斥量管道里有 token，等一下就返回。
    virtual bool isAbandonable()
    {
        return false;
    }
    // 互斥量专用：持有者线程/进程已经不在（没有走 ReleaseMutex）时，接管所有权
    // 并让调用方返回 WAIT_ABANDONED。未遗弃返回 false，调用方继续正常等待。
    virtual bool tryAcquireAbandoned()
    {
        return false;
    }
    virtual void lock() = 0;
    virtual void unlock() = 0;
    virtual void *getData() = 0;

    bool readSignal(bool bLock = true)
    {
#if SFR_HOSTED
        // host: POSIX select()/fd_set live in winsock2 there; the handle
        // registry this class serves is provided by the freertos platform
        // layer instead, so the pipe-based poll path is not used.
        (void)bLock;
        return true;
#else
        if (bLock)
            lock();
        fd_set readfds;
        int fd = getReadFd();
        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = 0;
        FD_ZERO(&readfds);
        FD_SET(fd, &readfds);

        select(fd + 1, &readfds, NULL, NULL, &timeout);
        bool bSignal = FD_ISSET(fd, &readfds);
        if (bSignal)
        {
            char buffer[2] = { 0 };
            (void)read(fd, buffer, 1);
        }
        if (bLock)
            unlock();
        return bSignal;
#endif // SFR_HOSTED
    }
    bool writeSignal()
    {
#if SFR_HOSTED
        // host: see readSignal -- pipe-backed signalling is not used here
        return true;
#else
        int fd = getWriteFd();
        return write(fd, "a", 1) == 1;
#endif
    }
};

static void FreeSynObj(void *ptr)
{
    _SynHandle *sysHandle = (_SynHandle *)ptr;
    delete sysHandle;
}

inline static HANDLE NewSynHandle(_SynHandle *synObj)
{
    return new _Handle(SYN_OBJ, synObj, FreeSynObj);
}

static _SynHandle *GetSynHandle(HANDLE h)
{
    if(!h || h == INVALID_HANDLE_VALUE)
        return nullptr;
    _Handle *handle = AsHandle(h);
    if (handle->type != SYN_OBJ)
        return nullptr;
    return (_SynHandle *)handle->ptr;
}


struct PipeSynHandle : _SynHandle
{
    std::recursive_mutex mutex;
    int fd[2];
    PipeSynHandle()
    {
        fd[0] = fd[1] = -1;
    }

    ~PipeSynHandle()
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

    bool init(LPCSTR pszName __attribute__((unused)), void *initData __attribute__((unused))) override
    {
#if SFR_HOSTED
        // host: no POSIX pipe(); this class is not used on the host build
        (void)fd;
        return false;
#else
        return pipe(fd) != -1;
#endif
    }

    virtual LPCSTR getName()  const override
    {
        return nullptr;
    }
};

#endif//_SYN_HANDLE_H_