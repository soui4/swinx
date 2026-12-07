#include "wndobj.h"
#include "log.h"
#define kLogTag "_Window"

_Window::_Window(uint32_t extraLen)
    : cRef(1)
    , objOpaque(0)
    , hdc(0)
    , bmp(0)
    , iconBig(0)
    , iconSmall(0)
    , nPainting(0)
    , nSizing(0)
    , msgRecusiveCount(0)
    , bDestroyed(FALSE)
    , bCaretVisible(FALSE)
    , htCode(HTNOWHERE)
    , crKey(CR_INVALID)
    , byAlpha(0xff)
    , showSbFlags(0)
    , hAppRgn(NULL)
    , bClipPushed(FALSE)
    , rcClipPushed{ 0, 0, 0, 0 }
    , parent(0)
    , owner(0)
#if defined(SWINX_USE_X11) || defined(SWINX_USE_WAYLAND)
    , plat()
#endif
    , wIDmenu(0)
    , helpContext(0)
    , flags(0)
    , dropTarget(NULL)
    , dragData(NULL)
    , userdata(0)
    , hIMC(NULL)
    , hSysMenu(0)
    , pPrivData(nullptr)
    , cbWndExtra(extraLen)
{
    invalid.hRgn = CreateRectRgn(0, 0, 0, 0);
    invalid.bErase = TRUE;
    hoverInfo.dwHoverTime = DEF_HOVER_DELAY;
    hoverInfo.dwFlags = 0;
    hoverInfo.uHoverState = HS_Leave;
    if (cbWndExtra > 0)
    {
        extra = (char *)calloc(cbWndExtra, 1);
    }
    else
    {
        extra = nullptr;
    }
}

_Window::~_Window()
{
#if defined(SWINX_USE_X11)
    assert(plat.cmap == 0);
    assert(plat.backing.pixmap == 0);
#elif defined(SWINX_USE_WAYLAND)
    assert(plat.frame == 0);
    assert(plat.frameContent == 0);
#endif
    assert(hIMC == 0);
    assert(pPrivData == nullptr);
    if (dropTarget)
    {
        dropTarget->Release();
    }
    if (dragData)
    {
        dragData->Release();
    }
    if (hdc)
    {
        DeleteDC(hdc);
        hdc = nullptr;
    }
    if (bmp)
    {
        DeleteObject(bmp);
        bmp = nullptr;
    }
    if (invalid.hRgn)
    {
        DeleteObject(invalid.hRgn);
        invalid.hRgn = NULL;
    }
    if (hAppRgn)
    {
        DeleteObject(hAppRgn);
        hAppRgn = NULL;
    }
    if (hSysMenu)
    {
        DestroyMenu(hSysMenu);
        hSysMenu = 0;
    }
    if (extra)
        free(extra);
}

//---------------------------------------------------------------
WndObj::WndObj(const WndObj &src)
{
    wnd = src.wnd;
    if (wnd)
    {
        wnd->Lock();
    }
}

//_Window *pWnd must be locked before call
WndObj::WndObj(_Window *pWnd)
    : wnd(pWnd)
{
}

WndObj::~WndObj()
{
    reset();
}

void WndObj::operator=(const WndObj &src)
{
    if (wnd)
    {
        wnd->Unlock();
        wnd = nullptr;
    }
    wnd = src.wnd;
    if (wnd)
    {
        wnd->Lock();
    }
}

void WndObj::reset()
{
    if (wnd)
    {
        wnd->Unlock();
        wnd = nullptr;
    }
}

//---------------------------------------------------------
// Function-local statics behind accessors, NOT namespace-scope objects:
// bare metal (FreeRTOS) startup.c never runs __libc_init_array, so globals
// with constructors (std::map / std::recursive_mutex) are never initialized
// and locking them dead-locks.  Local statics construct on first use and are
// leak-on-purpose (never destructed) -- same rule as winobjs named objects.
static std::map<HWND, _Window *> &WndMap()
{
    static std::map<HWND, _Window *> *s_map = new std::map<HWND, _Window *>();
    return *s_map;
}

static std::recursive_mutex &WndMapMutex()
{
    static std::recursive_mutex *s_mutex = new std::recursive_mutex();
    return *s_mutex;
}

static _Window *get_win_ptr_and_lock(HWND hWnd)
{
    _Window *wnd = nullptr;
    { //重要：这里必须及时释放全局锁WndMapMutex()防止死锁。调用wnd->AddRef防止wnd被释放掉。
        std::unique_lock<std::recursive_mutex> lock(WndMapMutex());
        auto it = WndMap().find(hWnd);
        if (it == WndMap().end())
            return nullptr;
        wnd = it->second;
        wnd->AddRef();
    }
    if (wnd)
    {
        wnd->Lock();
        wnd->Release();
    }
    return wnd;
}

/**
 * @brief 获取窗口对象
 *
 * @param hWnd
 * @return WndObj
 * @note 窗口对象的引用计数会增加
 */
WndObj WndMgr::fromHwnd(HWND hWnd)
{
    _Window *wnd = get_win_ptr_and_lock(hWnd);
    return WndObj(wnd);
}

BOOL WndMgr::freeWindow(HWND hWnd)
{
    std::unique_lock<std::recursive_mutex> lock(WndMapMutex());
    auto it = WndMap().find(hWnd);
    if (it == WndMap().end())
        return FALSE;

    _Window *wndObj = it->second;
    WndMap().erase(it);

    // delete wndObj and release resource of the window object
    SLOG_STMD() << "freeWindow:" << hWnd;
    wndObj->Release();
    return TRUE;
}

BOOL WndMgr::insertWindow(HWND hWnd, _Window *pWnd)
{
    std::unique_lock<std::recursive_mutex> lock(WndMapMutex());
    SLOG_STMD() << "insertWindow:" << hWnd;
    auto res = WndMap().insert(std::make_pair(hWnd, pWnd));
    return res.second;
}

void WndMgr::enumerate(const std::function<void(HWND, _Window *)> &fn)
{
    std::unique_lock<std::recursive_mutex> lock(WndMapMutex());
    for (auto &it : WndMap())
        fn(it.first, it.second);
}
