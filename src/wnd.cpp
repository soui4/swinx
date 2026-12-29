#include <sfr_config.h>
#include <windows.h>
#include <wnd.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "class.h"
#include "SConnection.h"
#include "sdc.h"
#include "uimsg.h"
#include "hook.h"
#include "uimsg.h"
#include "sharedmem.h"
#include "tostring.h"
#include "wndobj.h"
#include "sfr_config.h" /* SFR_PLATFORM：freertos 端口没有真实窗口系统，见 §2.1 */
#include "debug.h"
#if defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM
#include "SDragdrop.h"
#endif // defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM
#include "synhandle.h"
#include "cmnctl32/builtin_classname.h"
#include "wndclip.h"
#define kLogTag "wnd"

// Same as ReleaseDC(), but with bCommit = FALSE the pair is balanced and the
// DC state is restored without presenting the canvas.  Used by the WM_PAINT
// erase phase, which runs before the new frame has been drawn.
static int ReleaseDCInternal(HWND hWnd, HDC hdc, BOOL bCommit);

using namespace swinx;

enum SbPart
{
    SB_RAIL = 100
};

enum
{
    TIMER_STARTAUTOSCROLL = -1000,
    TIMER_AUTOSCROLL,
};
enum
{
    SPAN_STARTAUTOSCROLL = 500,
    SPAN_AUTOSCROLL = 100,
};

static LONG_PTR get_win_data(const void *ptr, UINT size)
{
    if (size == sizeof(WORD))
    {
        WORD ret;
        memcpy(&ret, ptr, sizeof(ret));
        return ret;
    }
    else if (size == sizeof(DWORD))
    {
        DWORD ret;
        memcpy(&ret, ptr, sizeof(ret));
        return ret;
    }
    else
    {
        LONG_PTR ret;
        memcpy(&ret, ptr, sizeof(ret));
        return ret;
    }
}

/* helper for set_window_long */
static inline void set_win_data(void *ptr, LONG_PTR val, UINT size)
{
    if (size == sizeof(WORD))
    {
        WORD newval = val;
        memcpy(ptr, &newval, sizeof(newval));
    }
    else if (size == sizeof(DWORD))
    {
        DWORD newval = val;
        memcpy(ptr, &newval, sizeof(newval));
    }
    else
    {
        memcpy(ptr, &val, sizeof(val));
    }
}

#if defined(__APPLE__)
static BOOL InitWndDC(HWND hwnd, int cx, int cy)
{
    assert(hwnd);
    WndObj wndObj = WndMgr::fromHwnd(hwnd);
    assert(wndObj);
    if (cx <= 0)
        cx = 1;
    if (cy <= 0)
        cy = 1;
    HBITMAP hBmp = CreateCompatibleBitmap(NULL, cx, cy);
    if (!hBmp)
        return FALSE;
    wndObj->bmp = hBmp;
    wndObj->hdc = new _SDC(hwnd);
    SelectObject(wndObj->hdc, hBmp);
    return TRUE;
}
#else
static BOOL InitWndDC(HWND hwnd, int cx, int cy)
{
    assert(hwnd);
    WndObj wndObj = WndMgr::fromHwnd(hwnd);
    assert(wndObj);
    cairo_surface_t *surface = wndObj->mConnection->CreateWindowSurface(hwnd, cx, cy);
    wndObj->bmp = (HBITMAP)InitGdiObj(OBJ_BITMAP, surface);
    wndObj->hdc = new _SDC(hwnd);
    SelectObject(wndObj->hdc, wndObj->bmp);
    return TRUE;
}
#endif

static BOOL GetScrollBarRect(HWND hWnd, UINT uSb, RECT *pRc)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    memset(pRc, 0, sizeof(RECT));
    if (!(wndObj->showSbFlags & uSb))
        return FALSE;
    if (uSb != SB_VERT && uSb != SB_HORZ)
    {
        memset(pRc, 0, sizeof(RECT));
        return FALSE;
    }
    *pRc = wndObj->rc;
    OffsetRect(pRc, -pRc->left, -pRc->top);
    if (wndObj->dwStyle & WS_BORDER)
    {
        int cxEdge = GetSystemMetrics(SM_CXEDGE);
        int cyEdge = GetSystemMetrics(SM_CYEDGE);
        InflateRect(pRc, -cxEdge, -cyEdge);
    }
    int cxHscroll = GetSystemMetrics(SM_CXVSCROLL);
    int cyVscroll = GetSystemMetrics(SM_CYHSCROLL);
    if (uSb == SB_VERT)
    {
        if (wndObj->showSbFlags & SB_HORZ)
            pRc->bottom -= cxHscroll;
        pRc->left = pRc->right - cyVscroll;
    }
    else
    {
        if (wndObj->showSbFlags & SB_VERT)
            pRc->right -= cyVscroll;
        pRc->top = pRc->bottom - cxHscroll;
    }
    return pRc->left < pRc->right && pRc->top < pRc->bottom;
}

static RECT GetScrollBarPartRect(BOOL bVert, const SCROLLINFO *pSi, int iPart, LPCRECT rcAll)
{
    int cx = GetSystemMetrics(bVert ? SM_CXVSCROLL : SM_CYHSCROLL);
    int nThumbMin = GetSystemMetrics(bVert ? SM_CYMINTRACK : SM_CXMINTRACK);

    __int64 nTrackPos = pSi->nTrackPos;
    RECT rcRet = { 0, 0, cx, 0 };

    if (pSi->nPage == 0)
        return rcRet;
    int nMax = pSi->nMax;
    if (nMax < pSi->nMin + (int)pSi->nPage - 1)
        nMax = pSi->nMin + pSi->nPage - 1;

    if (nTrackPos == -1)
        nTrackPos = pSi->nPos;
    int nLength = bVert ? (rcAll->bottom - rcAll->top) : (rcAll->right - rcAll->left);
    if (nLength <= 0)
        return rcRet;

    int nArrowHei = cx;
    int nInterHei = nLength - 2 * nArrowHei;
    if (nInterHei < 0)
        nInterHei = 0;
    int nSlideHei = pSi->nPage * nInterHei / (nMax - pSi->nMin + 1);
    if (nMax == (int)(pSi->nMin + pSi->nPage - 1))
        nSlideHei = nInterHei;
    if (nSlideHei < nThumbMin)
        nSlideHei = nThumbMin;
    if (nInterHei < nThumbMin)
        nSlideHei = 0;
    int nEmptyHei = nInterHei - nSlideHei;
    if (nInterHei == 0)
        nArrowHei = nLength / 2;

    rcRet.bottom = nArrowHei;

    if (iPart == SB_RAIL)
    {
        rcRet.bottom = nLength;
        InflateRect(&rcRet, 0, -nArrowHei);
        goto end;
    }
    if (iPart == SB_LINEUP)
        goto end;
    rcRet.top = rcRet.bottom;
    if ((pSi->nMax - pSi->nMin - pSi->nPage + 1) == 0)
        rcRet.bottom += nEmptyHei / 2;
    else
        // Offset by nMin so the thumb tracks (nPos - nMin) over the effective
        // range, matching the Windows system scrollbar (nMin is not always 0).
        rcRet.bottom += (int)(nEmptyHei * (nTrackPos - pSi->nMin) / (pSi->nMax - pSi->nMin - pSi->nPage + 1));
    if (iPart == SB_PAGEUP)
        goto end;
    rcRet.top = rcRet.bottom;
    rcRet.bottom += nSlideHei;
    if (iPart == SB_THUMBTRACK)
        goto end;
    rcRet.top = rcRet.bottom;
    rcRet.bottom = nLength - nArrowHei;
    if (iPart == SB_PAGEDOWN)
        goto end;
    rcRet.top = rcRet.bottom;
    rcRet.bottom = nLength;
    if (iPart == SB_LINEDOWN)
        goto end;
end:
    if (!bVert)
    {
        rcRet.left = rcRet.top;
        rcRet.right = rcRet.bottom;
        rcRet.top = 0;
        rcRet.bottom = cx;
    }
    OffsetRect(&rcRet, rcAll->left, rcAll->top);
    return rcRet;
}

static int ScrollBarHitTest(BOOL bVert, const SCROLLINFO *pSi, LPCRECT rcAll, POINT pt)
{
    const int parts[] = { SB_THUMBTRACK, SB_LINEUP, SB_LINEDOWN, SB_PAGEUP, SB_PAGEDOWN };
    for (int i = 0, c = ARRAYSIZE(parts); i < c; i++)
    {
        RECT rc = GetScrollBarPartRect(bVert, pSi, parts[i], rcAll);
        if (PtInRect(&rc, pt))
            return parts[i];
    }
    return -1;
}

/* ---------------------------------------------------------------------------
 * WS_CHILD 窗口的客户区裁剪
 *
 * Win32 契约是"子窗口不得出现在父窗口客户区之外"（规则与推导见 wndclip.h）。swinx 的
 * 每扇 HWND 都是真实原生窗口，原生窗口系统不做这条裁剪，所以由这里补上：算出本窗口的
 * 可行区域，与 app 自己 SetWindowRgn 设置的区域求交，再交给平台落地（X11 XShape /
 * macOS CAShapeLayer 蒙版）。
 * -------------------------------------------------------------------------*/

/* 把本窗口的裁剪区域下发给平台。
 * bForce 为 TRUE 时即使"整窗可见"也要下发一次——用于 app 撤销自己的区域。 */
static BOOL SbRefreshWindowClip(HWND hWnd, BOOL bForce)
{
#if SFR_PLATFORM
    /* FreeRTOS 平台没有平台窗口系统（SConnection 为 mobile 形状），客户区
       裁剪没有平台落地；且这里的深层窗口锁重入会触发 bare-metal 垫片
       （FreeRTOS 递归互斥量）下的挂死，直接跳过。 */
    (void)hWnd;
    (void)bForce;
    return TRUE;
#else
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj || wndObj->bDestroyed)
        return FALSE;
    /* "整窗可见"的判据取平台真实矩形：wndObj->rc 在部分路径上未必已经更新 */
    RECT rcWnd;
    if (!GetWindowRect(hWnd, &rcWnd))
        return FALSE;
    OffsetRect(&rcWnd, -rcWnd.left, -rcWnd.top);

    RECT rcClip;
    BOOL bClipped = SbGetWindowClientClip(hWnd, &rcClip);
    RECT rcWant;
    BOOL bNeedClip = SbCalcClipWant(&rcWnd, bClipped, &rcClip, &rcWant);
    /* 平台侧不会自己清理区域：下发过就必须显式撤销，所以这里比的是"平台侧现在挂
       着什么"（判定见 wndclip.h 的 SbNeedPushClipRgn），而不是"期望状态是什么"。
       漏掉撤销会让"先 0 尺寸建窗、再摆到真实几何"的子窗口永远挂着空区域——整片不
       显示（demos/uieditor 的真实子窗口就是这样建出来的）。
       反向同理：期望与现状一致时一次都不该下发。下发会动到平台的渲染表面
       （macOS setNsWindowRgn 切 wantsLayer 并重绘），空转下发会把上层正在排队的
       绘制/失效打断——子窗口自己的滚动条就是这么丢的。 */
    BOOL bPush = SbNeedPushClipRgn(bNeedClip ? &rcWant : NULL, wndObj->bClipPushed, &wndObj->rcClipPushed, bForce);
    if (!bPush)
        return TRUE;

    if (!bNeedClip)
    {
        /* 不需要裁剪：把 app 的区域原样下发；没有则传 NULL，即取消区域 */
        wndObj->bClipPushed = FALSE;
        return wndObj->mConnection->SetWindowRgn(hWnd, wndObj->hAppRgn);
    }

    HRGN hClip = CreateRectRgnIndirect(&rcWant);
    if (!hClip)
        return FALSE;
    if (wndObj->hAppRgn)
        CombineRgn(hClip, hClip, wndObj->hAppRgn, RGN_AND);
    wndObj->bClipPushed = TRUE;
    wndObj->rcClipPushed = rcWant;
    BOOL bRet = wndObj->mConnection->SetWindowRgn(hWnd, hClip);
    DeleteObject(hClip);
    return bRet;
#endif /* SFR_PLATFORM */
}

/* 子窗口的可行区域取决于父窗口的客户区，所以父窗口的几何/样式一变，就要带着直接
   子窗口一起重算。只管直接子窗口：更深的层级由它们各自的父窗口触发。 */
static void SbRefreshChildClips(HWND hWnd)
{
#if !SFR_PLATFORM
    HWND hChild = GetWindow(hWnd, GW_CHILD);
    while (hChild)
    {
        SbRefreshWindowClip(hChild, FALSE);
        hChild = GetWindow(hChild, GW_HWNDNEXT);
    }
#else
    (void)hWnd;
#endif
}

BOOL InvalidateRect(HWND hWnd, const RECT *lpRect, BOOL bErase)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj || wndObj->bDestroyed)
        return FALSE;
    if (wndObj->nSizing > 0)
        return TRUE;
    RECT rcClient;
    if (!lpRect)
    {
        GetWindowRect(hWnd, &rcClient);
        OffsetRect(&rcClient, -rcClient.left, -rcClient.top);
        lpRect = &rcClient;
    }
    if (IsRectEmpty(lpRect))
            return FALSE;
    // AddRectToRegion (region.h) accumulates the rect into the dirty region;
    // its exact fast cases (empty dest / single-rect / sweep) avoid a temp
    // region union, and the generic fallback is bit-identical to
    // CombineRgn(RGN_OR).  The pre-11.8 sequence below cost 0.75ms per call
    // on the ESP32-S3 -- a GDI handle alloc + free plus a band merge, for
    // what is usually a single rectangle.
    AddRectToRegion(wndObj->invalid.hRgn, lpRect);
    wndObj->invalid.bErase = wndObj->invalid.bErase || bErase;
    wndObj->mConnection->SendExposeEvent(hWnd, lpRect);
    return TRUE;
}

BOOL GetUpdateRect(HWND hWnd, LPRECT lpRect, BOOL bErase)
{
    if (!lpRect)
        return FALSE;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    GetRgnBox(wndObj->invalid.hRgn, lpRect);
    if (bErase)
    {
        SetRectRgn(wndObj->invalid.hRgn, 0, 0, 0, 0);
    }
    return TRUE;
}

/***********************************************************************
 *           WIN_CreateWindowEx
 *
 * Implementation of CreateWindowEx().
 */
static HWND WIN_CreateWindowEx(CREATESTRUCT *cs, LPCSTR className, HINSTANCE module)
{
    WNDCLASSEXA clsInfo = {};
    ATOM clsAtom = GetClassInfoExA(module, className, &clsInfo);
    if (!clsAtom)
    {
        return NULL;
    }
    // The FreeRTOS port identifies the owning thread by its task handle --
    // SConnection's constructor uses GetCurrentThreadId() (SConnection.cpp:149),
    // so the window's tid has to come from the same source.
    //  * bare metal: swinx's own pthread_self() shim (winobjs.cpp) wraps
    //    GetCurrentThreadId(), so either call would do;
    //  * ESP-IDF: libpthread's pthread_self() returns an esp_pthread_t* and
    //    assert()s for tasks that were not created by pthread_create(), which
    //    is exactly the UI task here -- it must not be called.
    // Using GetCurrentThreadId() directly is correct on both.
#if SFR_PLATFORM
    tid_t tid = (tid_t)GetCurrentThreadId();
#else
    tid_t tid = (tid_t)pthread_self();
#endif
    SConnection *conn = SConnMgr::instance()->getConnection(tid);

    _Window *pWnd = new _Window(clsInfo.cbWndExtra);
    pWnd->tid = tid;
    pWnd->hdc = nullptr;

    HWND hParent = cs->hwndParent;
    BOOL isMsgWnd = hParent == HWND_MESSAGE;
    BOOL isTransparent = cs->dwExStyle & WS_EX_TRANSPARENT;
    cs->dwExStyle &= ~WS_EX_TRANSPARENT;
    if (isMsgWnd)
    {
        hParent = 0;
        cs->cx = cs->cy = 1;
    }
    pWnd->mConnection = conn;
    pWnd->state = WS_Normal;
    pWnd->dwStyle = cs->style & (~WS_VISIBLE); // remove visible

    if (pWnd->dwStyle & WS_CAPTION)
    {
        pWnd->dwStyle &= ~WS_BORDER; // remove border
    }
    RECT rcInit = { cs->x, cs->y, cs->x + (int)cs->cx, cs->y + (int)cs->cy };
    pWnd->dwExStyle = cs->dwExStyle;
    pWnd->hInstance = module;
    pWnd->clsAtom = clsAtom;
    pWnd->bAutoDblClick = clsInfo.style & CS_DBLCLKS;
    pWnd->iconSmall = pWnd->iconBig = nullptr;
    pWnd->parent = hParent;
    pWnd->owner = (pWnd->dwStyle & WS_CHILD) ? 0 : hParent;
    pWnd->winproc = clsInfo.lpfnWndProc;
    pWnd->rc = rcInit;
    pWnd->showSbFlags |= (cs->style & WS_HSCROLL) ? SB_HORZ : 0;
    pWnd->showSbFlags |= (cs->style & WS_VSCROLL) ? SB_VERT : 0;
#if defined(__linux__) && !defined(__OHOS__) && !defined(__ANDROID__) && !SFR_PLATFORM && !defined(SWINX_USE_WAYLAND)
    int depth = XCB_COPY_FROM_PARENT;
#else
    int depth = 24;
#endif
    if ((pWnd->dwExStyle & WS_EX_COMPOSITED) && !(pWnd->dwStyle & WS_CHILD) && conn->IsScreenComposited())
    {
        pWnd->dwStyle &= ~WS_CAPTION;
        depth = 32;
    }
    else
    {
        pWnd->dwExStyle &= ~WS_EX_COMPOSITED;
    }

    HWND hWnd = conn->OnWindowCreate(pWnd, cs, depth);
    if (!hWnd)
    {
        delete pWnd;
        return 0;
    }
    BOOL ok = WndMgr::insertWindow(hWnd, pWnd);
    assert(ok);
    if (strcmp(cs->lpszClass, WC_MENUA) != 0 && (cs->style & WS_SYSMENU))
    {
        pWnd->hSysMenu = CreatePopupMenu();
    }
    SetWindowLongPtrA(hWnd, GWLP_ID, (LONG_PTR)cs->hMenu);
    if (!(cs->style & WS_CHILD))
        SetParent(hWnd, cs->hwndParent);
    InitWndDC(hWnd, cs->cx, cs->cy);

    if (0 == SendMessageA(hWnd, WM_NCCREATE, 0, (LPARAM)cs) || 0 != SendMessageA(hWnd, WM_CREATE, 0, (LPARAM)cs))
    {
        conn->OnWindowDestroy(hWnd, pWnd);
        WndMgr::freeWindow(hWnd);
        return 0;
    }

    if (memcmp(&pWnd->rc, &rcInit, sizeof(RECT)) == 0)
    { // notify init size and pos
        SetWindowPos(hWnd, 0, cs->x, cs->y, cs->cx, cs->cy, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (clsInfo.hIconSm)
    {
        SendMessageA(hWnd, WM_SETICON, ICON_SMALL, (LPARAM)clsInfo.hIconSm);
    }
    if (clsInfo.hIcon)
    {
        SendMessageA(hWnd, WM_SETICON, ICON_BIG, (LPARAM)clsInfo.hIconSm);
    }
    if (cs->dwExStyle & WS_EX_TOPMOST)
    {
        SetWindowPos(hWnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    }
    if (isTransparent)
    {
        conn->SetWindowMsgTransparent(hWnd, pWnd, TRUE);
    }
    if (!isMsgWnd && cs->style & WS_VISIBLE)
    {
        ShowWindow(hWnd, SW_SHOW);
        InvalidateRect(hWnd, NULL, TRUE);
    }

    return hWnd;
}

HWND WINAPI CreateWindowA(LPCSTR lpClassName, LPCSTR lpWindowName, DWORD dwStyle, int x, int y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam)
{
    return CreateWindowExA(0, lpClassName, lpWindowName, dwStyle, x, y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
}

HWND WINAPI CreateWindowW(LPCWSTR lpClassName, LPCWSTR lpWindowName, DWORD dwStyle, int x, int y, int nWidth, int nHeight, HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam)
{
    return CreateWindowExW(0, lpClassName, lpWindowName, dwStyle, x, y, nWidth, nHeight, hWndParent, hMenu, hInstance, lpParam);
}

/***********************************************************************
 *		CreateWindowExW (USER32.@)
 */
HWND WINAPI CreateWindowExW(DWORD exStyle, LPCWSTR className, LPCWSTR windowName, DWORD style, INT x, INT y, INT width, INT height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID data)
{
    std::string strClsName, strWndName;
    tostring(windowName, -1, strWndName);
    if (IS_INTRESOURCE(className))
    {
        return CreateWindowExA(exStyle, (LPCSTR)className, strWndName.c_str(), style, x, y, width, height, parent, menu, instance, data);
    }
    else
    {
        tostring(className, -1, strClsName);
        return CreateWindowExA(exStyle, strClsName.c_str(), strWndName.c_str(), style, x, y, width, height, parent, menu, instance, data);
    }
}

HWND WINAPI CreateWindowExA(DWORD exStyle, LPCSTR className, LPCSTR windowName, DWORD style, INT x, INT y, INT width, INT height, HWND parent, HMENU menu, HINSTANCE instance, LPVOID data)
{
    char szClassName[100];
    if (IS_INTRESOURCE(className))
    {
        if (!GetAtomNameA((ATOM)LOWORD(className), szClassName, 100))
            return 0;
        className = szClassName;
    }
    // SLOG_STMI()<<"CreateWindowExA, className="<<className;
    CREATESTRUCT cs;
    cs.lpCreateParams = data;
    cs.hInstance = instance;
    cs.hMenu = menu;
    cs.hwndParent = parent;
    cs.x = x;
    cs.y = y;
    cs.cx = width;
    cs.cy = height;
    cs.style = style;
    cs.lpszName = windowName;
    cs.lpszClass = className;
    cs.dwExStyle = exStyle;

    return WIN_CreateWindowEx(&cs, className, instance);
}

int GetClassNameA(HWND hWnd, LPSTR lpClassName, int nMaxCount)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->OnGetClassName(hWnd, lpClassName, nMaxCount);
}

int GetClassNameW(HWND hWnd, LPWSTR lpClassName, int nMaxCount)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    return GetAtomNameW(wndObj->clsAtom, lpClassName, nMaxCount);
}

BOOL WINAPI DestroyWindow(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        if (!wndObj->bDestroyed)
        {
            SendMessage(hWnd, WM_DESTROY, 0, 0);
        }
        return TRUE;
    }
    else
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        if (!conn->IsWindow(hWnd))
            return FALSE;
        PostMessage(hWnd, WM_DESTROY, 0, 0);
        return TRUE;
    }
}

BOOL WINAPI IsWindow(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return !wndObj->bDestroyed;
    }
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->IsWindow(hWnd);
}

BOOL ClientToScreen(HWND hWnd, LPPOINT ppt)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    ppt->x += wndObj->rc.left;
    ppt->y += wndObj->rc.top;
    int cxEdge = GetSystemMetrics(SM_CXEDGE);
    int cyEdge = GetSystemMetrics(SM_CYEDGE);
    if (wndObj->dwStyle & WS_BORDER)
    {
        ppt->x += cxEdge;
        ppt->y += cyEdge;
    }
    if (!(wndObj->dwStyle & WS_CHILD))
        return TRUE;
    HWND hParent = wndObj->parent;
    while (hParent)
    {
        WndObj wndObj = WndMgr::fromHwnd(hParent);
        if (!wndObj) // todo:hjx
            break;
        ppt->x += wndObj->rc.left;
        ppt->y += wndObj->rc.top;
        if (wndObj->dwStyle & WS_BORDER)
        {
            ppt->x += cxEdge;
            ppt->y += cyEdge;
        }
        if (!(wndObj->dwStyle & WS_CHILD))
            break;
        hParent = wndObj->parent;
    }
    return TRUE;
}

#ifdef SWINX_USE_WAYLAND
/* WM_NCHITTEST 按 Win32 语义收屏幕坐标，而 Wayland 指针事件给的是 surface
 * 局部坐标。ClientToScreen() 的规则是"局部坐标 + wndObj->rc 原点"，SOUI 的
 * SNcPainter::OnNcHitTest 正是拿这个口径的 client/window 矩形去比命中点。
 * CSD 内容窗的 rc 原点是应用坐标（居中后非 0），不换算会让整个上半客户区
 * 落进标题栏矩形 → HTCAPTION → 点击被当成 xdg_toplevel_move 吞掉（demo2）。
 * 装饰窗自己的 toplevel rc 已归一到 (0,0)，加 0 没有副作用。 */
static POINT wlHitTestPoint(_Window *wnd, POINT pt)
{
    if (wnd)
    {
        pt.x += wnd->rc.left;
        pt.y += wnd->rc.top;
    }
    return pt;
}
#endif

BOOL ScreenToClient(HWND hWnd, LPPOINT ppt)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;

    ppt->x -= wndObj->rc.left;
    ppt->y -= wndObj->rc.top;
    int cxEdge = GetSystemMetrics(SM_CXEDGE);
    int cyEdge = GetSystemMetrics(SM_CYEDGE);
    if (wndObj->dwStyle & WS_BORDER)
    {
        ppt->x -= cxEdge;
        ppt->y -= cyEdge;
    }
    if (!(wndObj->dwStyle & WS_CHILD))
        return TRUE;

    HWND hParent = wndObj->parent;
    while (hParent)
    {
        WndObj wndObj = WndMgr::fromHwnd(hParent);
        if (!wndObj) // todo:hjx
            break;
        ppt->x -= wndObj->rc.left;
        ppt->y -= wndObj->rc.top;
        if (wndObj->dwStyle & WS_BORDER)
        {
            ppt->x -= cxEdge;
            ppt->y -= cyEdge;
        }
        if (!(wndObj->dwStyle & WS_CHILD))
            break;
        hParent = wndObj->parent;
    }
    return TRUE;
}

HWND SetCapture(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;

    HWND oldCapture = wndObj->mConnection->SetCapture(hWnd);
    if (oldCapture != hWnd)
    {
        if (oldCapture)
            SendMessage(oldCapture, WM_CAPTURECHANGED, 0, (LPARAM)hWnd);
        SendMessage(hWnd, WM_CAPTURECHANGED, 0, (LPARAM)hWnd);
        // SLOG_FMTI("SetCapture hWnd=%d",(int)hWnd);
    }
    return oldCapture;
}

BOOL ReleaseCapture()
{
    // SLOG_FMTI("ReleaseCapture hWnd=%d",(int)GetCapture());
    SConnection *conn = SConnMgr::instance()->getConnection();
    HWND hCapture = conn->GetCapture();
    if (!hCapture)
        return FALSE;
    conn->ReleaseCapture();
    SendMessage(hCapture, WM_CAPTURECHANGED, 0, 0);
    return TRUE;
}

HWND GetCapture()
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->GetCapture();
}

static HRESULT HandleNcTestCode(HWND hWnd, UINT htCode)
{
#if defined(__ANDROID__) || defined(__IOS__)
    return -1;
#endif
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return -1;
    if (!(htCode >= HTCAPTION && htCode <= HTBOTTOMRIGHT) || htCode == HTVSCROLL || htCode == HTHSCROLL)
        return -2;
#ifdef SWINX_USE_WAYLAND
    /* Wayland 没有"标题栏"概念：自绘 NC 的 xdg_toplevel 移动/缩放必须由客户端
     * 拿 pointer press 的 serial 主动发 xdg_toplevel_move/resize（GTK
     * gdk_wayland_window_begin_move_drag 同款）；合成器随后独占整个拖动期的
     * pointer 事件。因此这里**不能**进下面的 SetWindowPos 模态循环——toplevel
     * 的 x/y 由合成器决定，SetWindowPos 写 wndObj->rc 无效，且合成器吞掉
     * WM_MOUSEMOVE/WM_LBUTTONUP 会让循环卡死。发一次请求即返回。 */
    wndObj->mConnection->beginWlDrag(hWnd, htCode);
    return 0;
#endif
    POINT ptClick;
    if (!wndObj->mConnection->GetCursorPos(&ptClick))
        return -1;
    // SLOG_STMI() << "HandleNcTestCode,code=" << htCode;
    RECT rcWnd = wndObj->rc;
    BOOL bQuit = FALSE;
    SetCapture(hWnd);
    SendMessageA(hWnd, WM_ENTERSIZEMOVE, 0, 0);
    for (; !bQuit;)
    {
        MSG msg;
        if (!WaitMessage())
            continue;
        while (PeekMessage(&msg, 0, 0, 0, TRUE))
        {
            if (CallMsgFilter(&msg, htCode == HTCAPTION ? MSGF_SIZE : MSGF_MOVE))
                continue;
            if (msg.message == WM_CANCELMODE)
            {
                bQuit = TRUE;
                break;
            }
            if (msg.message == WM_QUIT)
            {
                // SLOG_STMI() << "HandleNcTestCode,WM_QUIT";
                bQuit = TRUE;
                wndObj->mConnection->postMsg(msg.hwnd, msg.message, msg.wParam, msg.lParam);
                break;
            }
            else if (msg.message == WM_CANCELMODE)
            {
                bQuit = TRUE;
                break;
            }
            else if (msg.message == WM_LBUTTONUP)
            {
                // SLOG_STMI() << "HandleNcTestCode,WM_LBUTTONUP";
                bQuit = TRUE;
                break;
            }
            else if (msg.message == WM_MOUSEMOVE)
            {
#if defined(__OHOS__)
                if ((msg.wParam & MK_LBUTTON) == 0)
                {
                    bQuit = TRUE;
                    break;
                }
#endif

                POINT ptNow;
                wndObj->mConnection->GetCursorPos(&ptNow);
                switch (htCode)
                {
                case HTCAPTION:
                { // move window
                    int32_t x = rcWnd.left + ptNow.x - ptClick.x;
                    int32_t y = rcWnd.top + ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, x, y, 0, 0, SWP_NOZORDER | SWP_NOSIZE);
                }
                break;
                case HTTOP:
                { //
                    RECT rcNow = rcWnd;
                    rcNow.top += ptNow.y - ptClick.y;
                    SLOG_STMI() << "HandleNcTestCode SetWindowPos,cx=" << rcNow.right - rcNow.left << " cy=" << rcNow.bottom - rcNow.top;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER);
                }
                break;
                case HTBOTTOM:
                { //
                    RECT rcNow = rcWnd;
                    rcNow.bottom += ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER | SWP_NOMOVE);
                }
                break;
                case HTLEFT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.left += ptNow.x - ptClick.x;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER);
                }
                break;
                case HTRIGHT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.right += ptNow.x - ptClick.x;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER | SWP_NOMOVE);
                }
                break;
                case HTTOPLEFT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.left += ptNow.x - ptClick.x;
                    rcNow.top += ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER);
                }
                break;
                case HTTOPRIGHT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.right += ptNow.x - ptClick.x;
                    rcNow.top += ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER);
                }
                break;
                case HTBOTTOMLEFT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.left += ptNow.x - ptClick.x;
                    rcNow.bottom += ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER);
                }
                break;
                case HTSIZE:
                case HTBOTTOMRIGHT:
                {
                    RECT rcNow = rcWnd;
                    rcNow.right += ptNow.x - ptClick.x;
                    rcNow.bottom += ptNow.y - ptClick.y;
                    SetWindowPos(hWnd, 0, rcNow.left, rcNow.top, rcNow.right - rcNow.left, rcNow.bottom - rcNow.top, SWP_NOZORDER | SWP_NOMOVE);
                }
                break;
                }
            }
            else
            {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
        }
    }

    SendMessageA(hWnd, WM_EXITSIZEMOVE, 0, 0);
    ReleaseCapture();

    // SLOG_STMI() << "HandleNcTestCode,Quit";

    return 0;
}

static void UpdateWindowCursor(WndObj &wndObj, HWND hWnd, int htCode)
{
    if (htCode == HTCLIENT)
    {
        WNDCLASSEXA wc = {};
        GetClassInfoExA(wndObj->hInstance, MAKEINTRESOURCEA(wndObj->clsAtom), &wc);
        if (wc.hCursor)
        {
            wndObj->mConnection->SetCursor(hWnd, wc.hCursor);
        }
    }
    else if (htCode > HTCAPTION && htCode < HTBORDER)
    {
        LPCTSTR cursorId = nullptr;
        switch (htCode)
        {
        case HTLEFT:
        case HTRIGHT:
            cursorId = IDC_SIZEWE;
            break;
        case HTTOP:
        case HTBOTTOM:
            cursorId = IDC_SIZENS;
            break;
        case HTTOPLEFT:
        case HTBOTTOMRIGHT:
            cursorId = IDC_SIZENWSE;
            break;
        case HTTOPRIGHT:
        case HTBOTTOMLEFT:
            cursorId = IDC_SIZENESW;
            break;
        case HTSIZE:
            cursorId = IDC_SIZE;
            break;
        default:
            cursorId = IDC_ARROW;
            break;
        }
        // SLOG_STMI()<<"UpdateWindowCursor, hWnd="<<hWnd<<" cursor="<<(WORD)(ULONG_PTR)cursorId;
        wndObj->mConnection->SetCursor(hWnd, LoadCursor(wndObj->hInstance, cursorId));
    }
}

static BOOL ActiveWindow(HWND hWnd, BOOL bMouseActive, UINT msg, UINT htCode)
{
    HWND hRoot = GetAncestor(hWnd, GA_ROOT);
    if (hRoot)
        hWnd = hRoot;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;

    BOOL bRet = FALSE;
    if ((wndObj->dwExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) == 0 && (wndObj->dwStyle & WS_DISABLED) == 0)
    {
        UINT maRet = 0;
        HWND oldActive = wndObj->mConnection->GetActiveWnd();
        if (bMouseActive && oldActive != hWnd)
        {
            maRet = SendMessageA(hWnd, WM_MOUSEACTIVATE, (WPARAM)hWnd, MAKELPARAM(htCode, msg));
        }
        if (!bMouseActive || maRet == MA_ACTIVATE || maRet == MA_ACTIVATEANDEAT)
        {
            if (!wndObj->mConnection->SetActiveWindow(hWnd))
                return FALSE;
            SendMessageA(hWnd, WM_ACTIVATE, bMouseActive ? WA_CLICKACTIVE : WA_ACTIVE, (LPARAM)oldActive);
            if (IsWindow(oldActive))
            {
                SendMessageA(oldActive, WM_ACTIVATE, WA_INACTIVE, (LPARAM)hWnd);
            }
        }
        bRet = maRet == MA_ACTIVATEANDEAT || maRet == MA_NOACTIVATEANDEAT;
    }
    return bRet;
}

static void _InvalidCaret(HWND hWnd, WndObj &wndObj)
{
    const SConnection::CaretInfo *info = wndObj->mConnection->GetCaretInfo();
    assert(info->hOwner == hWnd);
    RECT rc = { info->x, info->y, info->x + info->nWidth, info->y + info->nHeight };
    InvalidateRect(hWnd, &rc, FALSE);
}

static void _DrawCaret(HWND hWnd, HDC hdc, WndObj &wndObj)
{
    const SConnection::CaretInfo *info = wndObj->mConnection->GetCaretInfo();
    assert(info->hOwner == hWnd);
    if (info->hBmp)
    {
        BITMAP bm;
        GetObjectA(info->hBmp, sizeof(bm), &bm);
        HDC memdc = CreateCompatibleDC(hdc);
        HGDIOBJ old = SelectObject(memdc, info->hBmp);
        BitBlt(hdc, info->x, info->y, bm.bmWidth, bm.bmHeight, memdc, 0, 0, R2_NOT);
        SelectObject(memdc, old);
        DeleteDC(memdc);
    }
    else
    {
        RECT rc = { info->x, info->y, info->x + info->nWidth, info->y + info->nHeight };
        InvertRect(hdc, &rc);
    }
}

LRESULT CallWindowProc(WNDPROC proc, HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return proc(hWnd, msg, wp, lp);
}

static LRESULT CallWindowObjProc(WndObj &wndObj, WNDPROC proc, HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    assert(wndObj);
    if (wndObj->bDestroyed)
        return -1;
    LRESULT ret = 0;
    LONG cLock = wndObj->FreeLock();
    ret = proc(hWnd, msg, wp, lp);
    wndObj->RestoreLock(cLock);
    return ret;
}

static LRESULT CallWindowProcPriv(WNDPROC proc, HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    LRESULT ret = 0;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return -1;
    BOOL bSkipMsg = FALSE;
    switch (msg)
    {
#if defined(__linux__) && !defined(__OHOS__) && !defined(__ANDROID__) && !SFR_PLATFORM && !defined(SWINX_USE_WAYLAND)
    case UM_XDND_DRAG_ENTER:
    {
        SLOG_STMI() << "UM_XDND_DRAG_ENTER!";
        DragEnterData *pDragEnterData = (DragEnterData *)lp;
        assert(pDragEnterData->pData);
        if (!wndObj->dropTarget)
        {
            SLOG_STMW() << "!!!!!!UM_XDND_DRAG_ENTER, should not run into here!";
            return 1;
        }
        if (wndObj->dragData)
        {
            SLOG_STMW() << "!!!!!!UM_XDND_DRAG_ENTER, should not run into here!";
            return 1;
        }
        wndObj->dragData = pDragEnterData->pData;
        wndObj->dragData->AddRef();
        XDndDataObjectProxy *dragData = pDragEnterData->pData;
        DWORD grfKeyState = 0; // no key state is available here.
        wndObj->dropTarget->DragEnter(dragData, grfKeyState, pDragEnterData->pt, &dragData->m_dwEffect);
        return 0;
    }
    case UM_XDND_DRAG_LEAVE:
    {
        SLOG_STMI() << "UM_XDND_DRAG_LEAVE!";

        if (!wndObj->dropTarget)
        {
            SLOG_STMW() << "!!!!!UM_XDND_DRAG_LEAVE should not run into here!";
            return 1;
        }
        (void)wndObj->dropTarget->DragLeave();
        if (wndObj->dragData)
        {
            wndObj->dragData->Release();
            wndObj->dragData = NULL;
            SLOG_STMI() << "UM_XDND_DRAG_LEAVE! set dragData to null";
        }
        return 0;
    }
    case UM_XDND_DRAG_OVER:
    {
        DragOverData *data = (DragOverData *)lp;
        if (!wndObj->dropTarget)
        {
            SLOG_STMW() << "!!!! UM_XDND_DRAG_OVER should not run into here!";
            return 1;
        }
        XDndDataObjectProxy *dragData = (XDndDataObjectProxy *)wndObj->dragData;
        if (dragData)
        {
            dragData->m_dwKeyState = data->dwKeyState;
            dragData->m_ptOver = data->pt;
            HRESULT hr = wndObj->dropTarget->DragOver(dragData->m_dwKeyState, data->pt, &dragData->m_dwEffect);
            // SLOG_STMI()<<"UM_XDND_DRAG_OVER, hr="<<hr<<" effedt="<<dragData->m_dwEffect<<" accept="<<(hr==S_OK);
            wndObj->mConnection->SendXdndStatus(hWnd, dragData->getSource(), hr == S_OK, dragData->m_dwEffect);
        }
        else
        {
            SLOG_STME() << "!!!!dragData is nullptr";
        }
        return 0;
    }
    case UM_XDND_DRAG_DROP:
    {
        SLOG_STMI() << "UM_XDND_DRAG_DROP!";
        if (!wndObj->dropTarget || !wndObj->dragData)
        {
            SLOG_STMW() << "should not run into here!";
            return 1;
        }
        XDndDataObjectProxy *dragData = (XDndDataObjectProxy *)wndObj->dragData;
        DWORD dwEffect = wp ? wp : dragData->m_dwEffect; // if wp is valid, using wp alse using dragover effect.
        HRESULT hr = wndObj->dropTarget->Drop(wndObj->dragData, dragData->m_dwKeyState, dragData->m_ptOver, &dwEffect);
        wndObj->mConnection->SendXdndFinish(hWnd, dragData->getSource(), hr == S_OK, dwEffect);
        if (wndObj->dragData)
        {
            wndObj->dragData->Release();
            wndObj->dragData = NULL;
        }
        SLOG_STMI() << "UM_XDND_DRAG_DROP, set dragData to null";
        return 0;
    }
#endif // defined(__linux__) && !defined(__OHOS__)
    case WM_LBUTTONDOWN:
#ifdef SWINX_USE_WAYLAND
        /* 合成器独占 xdg_toplevel_move/resize 时会吞掉 release/motion；即便平台层
         * 已清掉按键缓存，按下这一刻也不能盲信 wndObj->htCode：窗口刚 configure
         * 或拖动结束后可能还没有新的 hover 刷新它。按 Win32 语义在按下点重做一次
         * WM_NCHITTEST，确保 caption/edge 的分支用的是当前指针位置。 */
        {
            POINT ptHit;
            if (wndObj->mConnection->GetCursorPos(&ptHit))
            {
#ifdef SWINX_USE_WAYLAND
                ptHit = wlHitTestPoint(wndObj.data(), ptHit);
#endif
                UINT hitCode = (UINT)CallWindowObjProc(wndObj, proc, hWnd, WM_NCHITTEST, 0, MAKELPARAM(ptHit.x, ptHit.y));
                wndObj->htCode = (int)hitCode;
                if (CallWindowObjProc(wndObj, proc, hWnd, WM_SETCURSOR, (WPARAM)hWnd, hitCode) == 0)
                    UpdateWindowCursor(wndObj, hWnd, hitCode);
            }
        }
#endif
#if defined(__OHOS__) || defined(__ANDROID__) || defined(__IOS__)
        { // for mobile os
            POINT pt;
            wndObj->mConnection->GetCursorPos(&pt);
            wndObj->htCode = CallWindowObjProc(wndObj, proc, hWnd, WM_NCHITTEST, 0, MAKELPARAM(pt.x, pt.y));
            CallWindowObjProc(wndObj, proc, hWnd, WM_MOUSEMOVE, 0, lp);
        }
#endif
        bSkipMsg = (0 == HandleNcTestCode(hWnd, wndObj->htCode));
        if (bSkipMsg)
            break;
    // fall through: L/M/R button-down share the handling below
    case WM_MBUTTONDOWN:
    case WM_RBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_MBUTTONDBLCLK:
    case WM_RBUTTONDBLCLK:
    {
        bSkipMsg = ActiveWindow(hWnd, TRUE, msg, wndObj->htCode);
        if (!bSkipMsg && GetCapture() != hWnd)
        {
            POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            RECT rcClient;
            GetClientRect(hWnd, &rcClient);
            if (!PtInRect(&rcClient, pt))
            {
                CallWindowObjProc(wndObj, proc, hWnd, msg + WM_NCLBUTTONDOWN - WM_LBUTTONDOWN, wp, lp);
                bSkipMsg = TRUE;
            }
        }
    }
    break;
    case WM_MOUSEMOVE:
        if (wp == 0)
        {
            POINT pt;
            wndObj->mConnection->GetCursorPos(&pt);
#ifdef SWINX_USE_WAYLAND
            POINT ptHit = wlHitTestPoint(wndObj.data(), pt);
#else
            POINT ptHit = pt;
#endif
            int htCode = CallWindowObjProc(wndObj, proc, hWnd, WM_NCHITTEST, 0, MAKELPARAM(ptHit.x, ptHit.y));
#if defined(__APPLE__)
            DWORD dwStyle = GetWindowLong(hWnd, GWL_STYLE);
            if ((dwStyle & WS_DLGFRAME) && (dwStyle & WS_THICKFRAME))
            {
                if (htCode == HTBORDER || htCode == HTLEFT || htCode == HTRIGHT || htCode == HTTOP || htCode == HTBOTTOM || htCode == HTTOPLEFT || htCode == HTTOPRIGHT || htCode == HTBOTTOMLEFT || htCode == HTBOTTOMRIGHT)
                {
                    htCode = HTCLIENT; // disalbe soui defined resize logic.
                }
            }
#endif
            if (CallWindowObjProc(wndObj, proc, hWnd, WM_SETCURSOR, (WPARAM)hWnd, htCode) == 0)
            {
                UpdateWindowCursor(wndObj, hWnd, htCode);
            }
            if (htCode != wndObj->htCode)
            {
                int oldHtCode = wndObj->htCode;
                wndObj->htCode = htCode;
                if (htCode != HTCLIENT && oldHtCode == HTCLIENT)
                {
                    CallWindowObjProc(wndObj, proc, hWnd, WM_NCMOUSEHOVER, htCode, MAKELPARAM(pt.x, pt.y));
                    bSkipMsg = TRUE;
                }
                if (htCode == HTCLIENT && oldHtCode != HTCLIENT)
                {
                    /* 从非客户区进入客户区：Win32 先发 WM_NCMOUSELEAVE，随后仍把这条
                     * WM_MOUSEMOVE 派发给客户区。不能在这里吞掉它——SOUI 的 SHostWnd
                     * 在 OnMouseMove 里缓存最近一次客户区坐标，首条被吞会让缓存一直停在
                     * 初始化时的旧值；随后到达的 WM_MOUSEWHEEL 用这个旧坐标做命中测试，
                     * 就会落到错误的窗口上（wasm 首次滚轮不生效即此）。 */
                    CallWindowObjProc(wndObj, proc, hWnd, WM_NCMOUSELEAVE, htCode, MAKELPARAM(pt.x, pt.y));
                }
            }
            else if (htCode != HTCLIENT)
            {
                CallWindowObjProc(wndObj, proc, hWnd, WM_NCMOUSEMOVE, htCode, MAKELPARAM(pt.x, pt.y));
                bSkipMsg = TRUE;
            }
            if (!bSkipMsg && (wndObj->dwStyle & WS_DISABLED))
            {
                bSkipMsg = TRUE;
            }
        }
        break;
    case WM_MOUSEHOVER:
    {
        if (wndObj->hoverInfo.uHoverState != HS_Leave && (wndObj->hoverInfo.dwFlags & TME_HOVER))
        {
            wndObj->hoverInfo.uHoverState = HS_HoverDelay;
            DWORD delay = wndObj->hoverInfo.dwHoverTime;
            if (delay == HOVER_DEFAULT)
                delay = DEF_HOVER_DELAY;
            if (delay > 0)
            {
                SetTimer(hWnd, SConnection::TM_HOVERDELAY, delay, nullptr);
                bSkipMsg = TRUE;
            }
        }
        if (wndObj->hoverInfo.uHoverState == HS_HoverDelay)
        {
            wndObj->hoverInfo.uHoverState = HS_Hover;
        }
        else
        {
            bSkipMsg = TRUE;
        }
        break;
    }
    case WM_MOUSELEAVE:
    {
        if (wndObj->htCode != HTCLIENT)
        {
            POINT pt;
            wndObj->mConnection->GetCursorPos(&pt);
            CallWindowObjProc(wndObj, proc, hWnd, WM_NCMOUSELEAVE, HTNOWHERE, MAKELPARAM(pt.x, pt.y));
        }
        wndObj->htCode = HTNOWHERE;
        if (wndObj->hoverInfo.uHoverState != HS_Leave) // todo:hjx
        {
            wndObj->hoverInfo.uHoverState = HS_Leave;
            if (!(wndObj->hoverInfo.dwFlags & TME_LEAVE))
            {
                bSkipMsg = TRUE;
            }
        }

        break;
    }
    case WM_TIMER:
    {
        if (wp == (WPARAM)SConnection::TM_HOVERDELAY)
        {
            KillTimer(hWnd, wp);
            POINT ptCursor;
            GetCursorPos(&ptCursor);
            RECT rcWnd;
            GetWindowRect(hWnd, &rcWnd);
            BOOL isHover = PtInRect(&rcWnd, ptCursor);
            if (isHover && wndObj->hoverInfo.uHoverState == HS_HoverDelay)
            {
                ScreenToClient(hWnd, &ptCursor);
                CallWindowObjProc(wndObj, proc, hWnd, WM_MOUSEHOVER, 0, MAKELPARAM(ptCursor.x, ptCursor.y)); // delay send mouse hover
            }
            bSkipMsg = TRUE;
        }
        if (wp == (WPARAM)SConnection::TM_CARET && IsWindowVisible(hWnd))
        {
            _InvalidCaret(hWnd, wndObj);
            wndObj->bCaretVisible = !wndObj->bCaretVisible;
            bSkipMsg = TRUE;
        }
        if (wp == (WPARAM)SConnection::TM_FLASH)
        {
            KillTimer(hWnd, wp);
            FLASHWINFO info = {};
            info.cbSize = sizeof(info);
            info.hwnd = hWnd;
            info.dwFlags = FLASHW_STOP;
            FlashWindowEx(&info);
            bSkipMsg = TRUE;
        }
        break;
    }
    case WM_PAINT:
    {
        HDC hdc = GetDC(hWnd);
        if (lp)
        {
            HRGN hrgn = (HRGN)lp;
            int cxEdge = GetSystemMetrics(SM_CXEDGE);
            int cyEdge = GetSystemMetrics(SM_CYEDGE);
            if (wndObj->dwStyle & WS_BORDER)
                OffsetRgn(hrgn, -cxEdge, -cyEdge);
            CombineRgn(wndObj->invalid.hRgn, wndObj->invalid.hRgn, hrgn, RGN_OR);
            if (wndObj->dwStyle & WS_BORDER)
                OffsetRgn(hrgn, cxEdge, cyEdge);
        }
        SelectClipRgn(hdc, wndObj->invalid.hRgn);
        wndObj->nPainting++;
        if (wndObj->invalid.bErase || lp != 0)
        {
            CallWindowObjProc(wndObj, proc, hWnd, WM_ERASEBKGND, (WPARAM)hdc, 0);
            wndObj->invalid.bErase = FALSE;
        }
        // This block runs before the window procedure sees WM_PAINT, so no new
        // frame has been drawn yet.  Balance the GetDC pair, but do NOT present:
        // a normal ReleaseDC() would commit the stale/empty canvas here and the
        // user sees a black square before BeginPaint paints the real frame.
        ReleaseDCInternal(hWnd, hdc, FALSE);
        break;
    }
    case UM_SETTINGS:
    {
        if (wp == SETTINGS_DPI)
        {
            int oldDpi = HIWORD(lp);
            int newDpi = LOWORD(lp);
            float scale = newDpi * 1.0f / oldDpi;
            RECT rc = wndObj->rc;
            POINT ptCenter = { (rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2 };
            int wid = rc.right - rc.left;
            int hei = rc.bottom - rc.top;
            ptCenter.x *= scale;
            ptCenter.y *= scale;
            wid *= scale;
            hei *= scale;
            rc.left = rc.right = ptCenter.x;
            rc.top = rc.bottom = ptCenter.y;
            InflateRect(&rc, wid / 2, hei / 2);
            SLOG_STMI() << "WM_DPICHANGED, hWnd=" << hWnd << " scale=" << scale << " rc.left=" << rc.left << " rc.top=" << rc.top << " rc.right=" << rc.right << " rc.bottom=" << rc.bottom;
            CallWindowProcPriv(proc, hWnd, WM_DPICHANGED, MAKELONG(newDpi, newDpi), (LPARAM)&rc);
        }
        return 1;
    }
    case UM_STATE:
        switch (wp)
        {
        case SIZE_MINIMIZED:
            wndObj->state = WS_Minimized;
            wndObj->dwStyle |= WS_MINIMIZE;
            wndObj->dwStyle &= ~WS_MAXIMIZE;
            lp = 0;
            break;
        case SIZE_MAXIMIZED:
            wndObj->state = WS_Maximized;
            wndObj->dwStyle |= WS_MAXIMIZE;
            wndObj->dwStyle &= ~WS_MINIMIZE;
            lp = MAKELPARAM(wndObj->rc.right - wndObj->rc.left, wndObj->rc.bottom - wndObj->rc.top);
            break;
        case SIZE_RESTORED:
            wndObj->state = WS_Normal;
            wndObj->dwStyle &= ~(WS_MINIMIZE | WS_MAXIMIZE);
            lp = MAKELPARAM(wndObj->rc.right - wndObj->rc.left, wndObj->rc.bottom - wndObj->rc.top);
            break;
        }
        CallWindowObjProc(wndObj, proc, hWnd, WM_SIZE, wp, lp); // call size again
        return 1;
    case WM_MOVE:
        OffsetRect(&wndObj->rc, GET_X_LPARAM(lp) - wndObj->rc.left, GET_Y_LPARAM(lp) - wndObj->rc.top);
        break;
    case WM_SIZE:
        wp = wndObj->state;
        SIZE sz = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
// Apple and FreeRTOS rebuild the window bitmap on resize (new image surface
// + SelectObject rebinds hdc->cairo); the linux path swaps the surface inside
// the same HBITMAP object, which leaves hdc's cairo target stale on the
// software (FreeRTOS) renderer.
#if defined(__APPLE__) || SFR_PLATFORM
        if (wndObj->bmp && (sz.cx != wndObj->rc.right - wndObj->rc.left || sz.cy != wndObj->rc.bottom - wndObj->rc.top))
        {
            wndObj->rc.right = wndObj->rc.left + sz.cx;
            wndObj->rc.bottom = wndObj->rc.top + sz.cy;
            if (sz.cx > 0 && sz.cy > 0 && wndObj->hdc)
            {
                HBITMAP oldBmp = wndObj->bmp;
                HBITMAP newBmp = CreateCompatibleBitmap(NULL, sz.cx, sz.cy);
                if (newBmp)
                {
                    SelectObject(wndObj->hdc, newBmp);
                    wndObj->bmp = newBmp;
                    if (oldBmp)
                        DeleteObject(oldBmp);
                    // Resize 重建位图后，窗口 HDC 的 clip 记账(hClipRgn)仍残留
                    // 上一次客户区尺寸。BeginPaint 用 RGN_AND 把 update region
                    // 与这份旧 clip 求交，展开时 480∩304=304，新露出的行永不上屏。
                    // Linux 分支走 DeleteDC+new _SDC 天然把 clip 归零；Apple 分支
                    // 只换位图，必须显式清掉裁剪区(等价于重置为整个新窗口)，
                    // 让后续 BeginPaint 从"无裁剪=全集"开始求交。
                    SelectClipRgn(wndObj->hdc, NULL);
                    RECT rc = wndObj->rc;
                    OffsetRect(&rc, -rc.left, -rc.top);
                    InvalidateRect(hWnd, &rc, TRUE);
                }
            }
        }
#else // linux
        if (wndObj->bmp && (sz.cx != wndObj->rc.right - wndObj->rc.left || sz.cy != wndObj->rc.bottom - wndObj->rc.top))
        {
            wndObj->rc.right = wndObj->rc.left + sz.cx;
            wndObj->rc.bottom = wndObj->rc.top + sz.cy;
            // Win32 zero-size resize has no paintable surface; SOUI ignores
            // WM_SIZE(0,0) while a wrap-content relayout is pending.
            if (sz.cx > 0 && sz.cy > 0)
            {
                cairo_surface_t *surface = (cairo_surface_t *)GetGdiObjPtr(wndObj->bmp);
                surface = wndObj->mConnection->ResizeSurface(surface, hWnd, sz.cx, sz.cy);
                SetGdiObjPtr(wndObj->bmp, surface);
                /* DC 的 cairo 目标和裁剪基线都钉在旧表面上：表面在同一 HBITMAP
                 * 内被换掉后，SelectObject 遇到相同 bmp 会当作 no-op（gdi.cpp
                 * OBJ_BITMAP 分支），cairo 依旧写入已被孤立的旧表面——wasm 弹出窗
                 * (100x100 创建 -> MoveWindow 到最终尺寸)  resize 后所有绘制全部
                 * 丢失，上屏画布恒为全零（黑块）。重建 DC 回到 InitWndDC 的初始
                 * 状态：cairo 指向新表面、clip = 新表面全域。 */
                if (wndObj->hdc && wndObj->hdc->nSave == 0)
                {
                    DeleteDC(wndObj->hdc);
                    wndObj->hdc = new _SDC(hWnd);
                    SelectObject(wndObj->hdc, wndObj->bmp);
                }
                RECT rc = wndObj->rc;
                OffsetRect(&rc, -rc.left, -rc.top);
                InvalidateRect(hWnd, &rc, TRUE);
            }
        }
#endif
        wndObj->nSizing++;
        break;
    }
    wndObj->msgRecusiveCount++;
    wndObj->mConnection->BeforeProcMsg(hWnd, msg, wp, lp);
    if (!bSkipMsg)
    {
        LPARAM lp2 = lp;
        if ((wndObj->dwStyle & WS_BORDER) && msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST && msg != WM_MOUSEWHEEL && msg != WM_MOUSEHWHEEL)
        { // convert pos to remove border size
            POINT pt = { GET_X_LPARAM(lp2), GET_Y_LPARAM(lp2) };
            pt.x -= GetSystemMetrics(SM_CXBORDER);
            pt.y -= GetSystemMetrics(SM_CYBORDER);
            lp2 = MAKELPARAM(pt.x, pt.y);
        }
        UINT htCode = wndObj->htCode;
        if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST)
        { // call keyboard hook
            bSkipMsg = CallHook(WH_KEYBOARD, HC_ACTION, wp, lp);
        }
        else if (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)
        {
            MOUSEHOOKSTRUCT st;
            st.hwnd = hWnd;
            st.pt.x = GET_X_LPARAM(lp);
            st.pt.y = GET_Y_LPARAM(lp);
            st.wHitTestCode = htCode;
            bSkipMsg = CallHook(WH_MOUSE, HC_ACTION, msg, (LPARAM)&st);
        }
        {
            CWPSTRUCT st;
            st.hwnd = hWnd;
            st.message = msg;
            st.wParam = wp;
            st.lParam = lp;
            bSkipMsg = CallHook(WH_CALLWNDPROC, HC_ACTION, 0, (LPARAM)&st);
        }
        if (!bSkipMsg)
        {
            ret = CallWindowObjProc(wndObj, proc, hWnd, msg, wp, lp2);
        }
        {
            CWPRETSTRUCT st;
            st.hwnd = hWnd;
            st.message = msg;
            st.wParam = wp;
            st.lParam = lp;
            st.lResult = ret;
            CallHook(WH_CALLWNDPROCRET, HC_ACTION, 0, (LPARAM)&st);
        }
        if (msg == WM_PAINT)
        {
            if (wndObj->bCaretVisible)
            {
                _DrawCaret(hWnd, wndObj->hdc, wndObj);
            }
            CallWindowObjProc(wndObj, proc, hWnd, WM_NCPAINT, (LPARAM)wndObj->invalid.hRgn, 0); // call ncpaint
            SetRectRgn(wndObj->invalid.hRgn, 0, 0, 0, 0);                                       // clear current region
        }
    }
    wndObj->mConnection->AfterProcMsg(hWnd, msg, wp, lp, ret);
    if (msg == WM_PAINT)
    {
        wndObj->nPainting--;
    }
    else if (msg == WM_SIZE)
    {
        wndObj->nSizing--;
#if defined(__OHOS__)
        if (GET_X_LPARAM(lp) > 0 && GET_Y_LPARAM(lp) > 0)
        {
            InvalidateRect(hWnd, nullptr, TRUE);
        }
#endif
    }
    else if (msg == WM_DESTROY)
    {
        // Destroy owned top-level windows by scanning the in-process window
        // registry instead of EnumWindows(): on X11 EnumWindows issues a
        // synchronous xcb_query_tree round-trip to the root window for every
        // WM_DESTROY, adding ~80ms per destroyed window when a menubar owns
        // dozens of popup hosts. _Window::parent mirrors the in-process
        // GWLP_HWNDPARENT used by GetParent(), so no X11 tree walk is needed.
        // Collect the handles first because DestroyWindow() mutates the registry.
        std::vector<HWND> owned;
        WndMgr::enumerate([&](HWND hwnd, _Window *pWnd) {
            if (hwnd != hWnd && !pWnd->bDestroyed && !(pWnd->dwStyle & WS_CHILD) &&
                (HWND)pWnd->parent == hWnd)
                owned.push_back(hwnd);
        });
        for (size_t i = 0; i < owned.size(); ++i)
            DestroyWindow(owned[i]);
        // auto destory all children
        HWND hChild = GetWindow(hWnd, GW_CHILDLAST);
        while (hChild)
        {
            WndObj child = WndMgr::fromHwnd(hChild);
            if (child)
            {
                DestroyWindow(hChild);
            }
            else
            {
                // other process window, set it's parent to screen root
                wndObj->mConnection->SetParent(hChild, nullptr, 0);
            }
            hChild = GetWindow(hWnd, GW_CHILDLAST);
        }
        // destroy self
        CallWindowObjProc(wndObj, proc, hWnd, WM_NCDESTROY, 0, 0);
        wndObj->bDestroyed = TRUE;
    }
    if (0 == --wndObj->msgRecusiveCount && wndObj->bDestroyed)
    {
        // SLOG_STMI()<<"window destroy: hWnd="<<hWnd;
        wndObj->mConnection->OnWindowDestroy(hWnd, wndObj.data());
        WndMgr::freeWindow(hWnd);
    }
    return ret;
}

SharedMemory *PostIpcMessage(SConnection *connCur, HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, HANDLE &hEvt)
{
    if (!connCur->IsWindow(hWnd))
        return nullptr;
    suid_t uuid;
    IpcMsg::gen_suid(&uuid);
    std::string strName = IpcMsg::get_share_mem_name(uuid);
    // SLOG_STMI()<<"post ipc msg: share mem name="<<strName.c_str();
    SharedMemory *shareMem = new SharedMemory;

    int bufLen = 0;
    if (msg == WM_COPYDATA)
    {
        COPYDATASTRUCT *cds = (COPYDATASTRUCT *)lp;
        bufLen = sizeof(MsgLayout) + sizeof(DWORD) + cds->cbData;
        if (!shareMem->init(strName.c_str(), bufLen))
        {
            delete shareMem;
            return nullptr;
        }
        MsgLayout *ptr = (MsgLayout *)shareMem->buffer();
        ptr->ret = 0;
        ptr->wp = wp;
        ptr->lp = cds->dwData;
        DWORD *buf = (DWORD *)(ptr + 1);
        *buf = cds->cbData;
        if (cds->cbData > 0)
        {
            memcpy(buf + 1, cds->lpData, cds->cbData);
        }
    }
    else
    {
        bufLen = sizeof(MsgLayout);
        if (!shareMem->init(strName.c_str(), bufLen))
        {
            delete shareMem;
            return nullptr;
        }
        MsgLayout *ptr = (MsgLayout *)shareMem->buffer();
        ptr->ret = 0;
        ptr->wp = wp;
        ptr->lp = lp;
    }

    std::string evtName = IpcMsg::get_ipc_event_name(uuid);
    // SLOG_STMI()<<"post ipc msg: event name="<<evtName.c_str();

    hEvt = CreateEventA(nullptr, FALSE, FALSE, evtName.c_str());

    uint32_t data[5];
    data[0] = msg;
    memcpy(data + 1, uuid, sizeof(suid_t));
    connCur->SendClientMessage(hWnd, connCur->GetIpcAtom(), data, 5);
    return shareMem;
}

#define kMaxSendMsgStack 20
thread_local static int s_nCallStack = 0;
class CallStackCount {
  public:
    CallStackCount()
    {
        s_nCallStack++;
    }
    ~CallStackCount()
    {
        s_nCallStack--;
    }
};

static int CALLBACK CbEnumPopupWindow(HWND hwnd, LPARAM lParam)
{
    std::list<HWND> *lstPopups = (std::list<HWND> *)lParam;
    lstPopups->push_back(hwnd);
    return 1;
}

static LRESULT _SendMessageTimeout(BOOL bWideChar, HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, UINT fuFlags, UINT uTimeout, PDWORD_PTR lpdwResult)
{
    if (hWnd == HWND_BROADCAST)
    {
        // send message to all popup window owned by this process.
        if (uTimeout == INFINITE || uTimeout > 500)
            uTimeout = 500;
        std::list<HWND> lstPopups;
        EnumWindows(CbEnumPopupWindow, (LPARAM)&lstPopups);
        for (auto it : lstPopups)
        {
            _SendMessageTimeout(bWideChar, it, msg, wp, lp, fuFlags, uTimeout, NULL);
        }
        return 0;
    }
    CallStackCount stackCount;
    if (s_nCallStack > kMaxSendMsgStack)
        return -2;
    SConnection *connCur = SConnMgr::instance()->getConnection();
    WndObj pWnd = WndMgr::fromHwnd(hWnd);
    if (!pWnd)
    { // not the same process. send ipc message
        if (bWideChar)
        {
            SLOG_STME() << "ipc msg not support wide char api! msg=" << msg;
            return 0;
        }
        HANDLE hEvt = INVALID_HANDLE_VALUE;
        SharedMemory *shareMem = PostIpcMessage(connCur, hWnd, msg, wp, lp, hEvt);

        if (!shareMem)
        {
            return 0;
        }
        if (uTimeout == INFINITE)
            uTimeout = 1000;
        int ret = WAIT_FAILED;
        if (fuFlags & SMTO_BLOCK)
        {
            ret = WaitForSingleObject(hEvt, uTimeout);
        }
        else
        {
            MSG msg2;
            uint64_t ts0 = GetTickCount64();
            DWORD remain = uTimeout;
            for (;;)
            {
                ret = connCur->waitMutliObjectAndMsg(&hEvt, 1, remain, FALSE, QS_ALLINPUT);
                if (ret != WAIT_OBJECT_0 + 1)
                    break;
                // uTimeout must be accounted across the whole pump loop: the wait
                // returns early whenever *any* message (e.g. a WM_TIMER) is queued,
                // so relying on the per-call timeout alone lets a continuously
                // firing timer starve the deadline forever -> infinite pump.
                uint64_t elapse = GetTickCount64() - ts0;
                if (elapse >= uTimeout)
                {
                    ret = WAIT_TIMEOUT;
                    break;
                }
                remain = (DWORD)(uTimeout - elapse);
                if (PeekMessage(&msg2, 0, 0, 0, PM_REMOVE))
                {
                    if (msg2.message == WM_QUIT)
                    {
                        connCur->postMsg(msg2.hwnd, msg2.message, msg2.wParam, msg2.lParam);
                        break;
                    }
                    TranslateMessage(&msg2);
                    DispatchMessage(&msg2);
                }
            }
        }
        if (ret == WAIT_OBJECT_0)
        {
            _SynHandle *handle2 = GetSynHandle(hEvt);
            SLOG_STMI() << "ipc return event name=" << handle2->getName();

            MsgLayout *ptr = (MsgLayout *)shareMem->buffer();
            SLOG_STMW() << "PostIpcMessage ret 0, result:" << ptr->ret << " timeout:" << uTimeout;
            if (lpdwResult)
                *lpdwResult = ptr->ret;
        }
        else
        {
            SLOG_STMW() << "PostIpcMessage ret:" << ret << " timeout:" << uTimeout;
        }

        delete shareMem;
        CloseHandle(hEvt);
        return ret == WAIT_OBJECT_0;
    }
    if (pWnd->bDestroyed)
        return 0;
    SConnection *connWnd = SConnMgr::instance()->getConnection(pWnd->tid);
    if (!connWnd)
        return 0;
    if (connWnd == connCur)
    {
        // same thread,call wndproc directly.
        WNDPROC wndProc = (WNDPROC)GetWindowLongPtrA(hWnd, GWL_WNDPROC);
        assert(wndProc);
        if (bWideChar)
        {
            MSG msgWrap;
            msgWrap.message = msg;
            msgWrap.wParam = wp;
            msgWrap.lParam = lp;
            *lpdwResult = CallWindowProcPriv(wndProc, hWnd, WM_MSG_W2A, 0, (LPARAM)&msgWrap);
        }
        else
        {
            *lpdwResult = CallWindowProcPriv(wndProc, hWnd, msg, wp, lp);
        }
        return 1;
    }
    else
    {
        int ret = 0;
        HANDLE hEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        SendReply *reply = new SendReply(hEvt);
        connWnd->postMsg2(bWideChar, hWnd, msg, wp, lp, reply);
        if (fuFlags & SMTO_BLOCK)
        {
            ret = WaitForSingleObject(hEvt, uTimeout);
        }
        else
        {
            MSG msg;
            uint64_t ts0 = GetTickCount64();
            DWORD remain = uTimeout;
            for (;;)
            {
                ret = connCur->waitMutliObjectAndMsg(&hEvt, 1, remain, FALSE, QS_ALLINPUT);
                if (ret != WAIT_OBJECT_0 + 1)
                    break;
                // deadline must be tracked across iterations: a continuously firing
                // timer keeps the wait returning WAIT_OBJECT_0+1 forever (same trap
                // as the ipc branch above).
                uint64_t elapse = GetTickCount64() - ts0;
                if (uTimeout != INFINITE)
                {
                    if (elapse >= uTimeout)
                    {
                        ret = WAIT_TIMEOUT;
                        break;
                    }
                    remain = (DWORD)(uTimeout - elapse);
                }
                // Pump with NO hwnd filter: hWnd belongs to the *target* thread.
                // Filtering by it skips every message of this thread's own windows,
                // so a nested cross-thread send from the target thread (it may send
                // back to us while handling our message) could never be answered and
                // the pump would block forever. WM_QUIT is removed by the peek, so
                // re-post it before leaving, like the ipc branch does.
                if (PeekMessage(&msg, 0, 0, 0, PM_REMOVE))
                {
                    if (msg.message == WM_QUIT)
                    {
                        connCur->postMsg(msg.hwnd, msg.message, msg.wParam, msg.lParam);
                        break;
                    }
                    TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
            }
        }

        *lpdwResult = reply->ret;
        reply->Release();
        CloseHandle(hEvt);
        return ret == WAIT_OBJECT_0;
    }
}

LRESULT SendMessageTimeoutW(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, UINT fuFlags, UINT uTimeout, PDWORD_PTR lpdwResult)
{
    return _SendMessageTimeout(TRUE, hWnd, msg, wp, lp, fuFlags, uTimeout, lpdwResult);
}

LRESULT SendMessageTimeoutA(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, UINT fuFlags, UINT uTimeout, PDWORD_PTR lpdwResult)
{
    return _SendMessageTimeout(FALSE, hWnd, msg, wp, lp, fuFlags, uTimeout, lpdwResult);
}

BOOL SendNotifyMessageA(HWND hWnd __attribute__((unused)), UINT Msg __attribute__((unused)), WPARAM wParam __attribute__((unused)), LPARAM lParam __attribute__((unused)))
{
    return FALSE;
}

BOOL SendNotifyMessageW(HWND hWnd __attribute__((unused)), UINT Msg __attribute__((unused)), WPARAM wParam __attribute__((unused)), LPARAM lParam __attribute__((unused)))
{
    return FALSE;
}

#define DEF_SENDMSG_TIMEOUT 5000
LRESULT SendMessageA(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD_PTR ret = 0;
    SendMessageTimeoutA(hWnd, msg, wp, lp, 0, DEF_SENDMSG_TIMEOUT, &ret);
    return ret;
}

LRESULT SendMessageW(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    DWORD_PTR ret = 0;
    SendMessageTimeoutW(hWnd, msg, wp, lp, 0, DEF_SENDMSG_TIMEOUT, &ret);
    return ret;
}

BOOL PostMessageW(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    return PostMessageA(hWnd, msg, wp, lp);
}

BOOL PostMessageA(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WndObj pWnd = WndMgr::fromHwnd(hWnd);
    if (!pWnd)
    { // post ipc message
        HANDLE hEvt = INVALID_HANDLE_VALUE;
        auto conn = SConnMgr::instance()->getConnection();
        SharedMemory *shareMem = PostIpcMessage(conn, hWnd, msg, wp, lp, hEvt);
        if (!shareMem)
        {
            return FALSE;
        }
        shareMem->detach();
        CloseHandle(hEvt);
        delete shareMem;
        return TRUE;
    }
    auto conn = SConnMgr::instance()->getConnection(pWnd->tid);
    conn->postMsg(hWnd, msg, wp, lp);
    return TRUE;
}

void PostQuitMessage(int nExitCode)
{
    PostThreadMessage(GetCurrentThreadId(), WM_QUIT, nExitCode, 0);
}

static BOOL _SendMessageCallback(BOOL bWideChar, HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, SENDASYNCPROC lpCallBack, ULONG_PTR dwData)
{
    SConnection *connCur = SConnMgr::instance()->getConnection(GetCurrentThreadId());
    if (!connCur) // current thread must be a ui thread.
        return FALSE;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
    {
        if (bWideChar)
        {
            TRACE("ipc msg not support widechar, msg=%u\n", Msg);
            return FALSE;
        }
        // impl ipc callback
        HANDLE hEvt = INVALID_HANDLE_VALUE;
        SharedMemory *shareMem = PostIpcMessage(connCur, hWnd, Msg, wParam, lParam, hEvt);
        if (!shareMem)
        {
            return -1;
        }
        CallbackTaskIpc *task = new CallbackTaskIpc(hEvt, shareMem);
        task->hwnd = hWnd;
        task->uMsg = Msg;
        task->dwData = dwData;
        task->asyncProc = lpCallBack;
        connCur->postCallbackTask(task);
        CloseHandle(hEvt);
        return TRUE;
    }
    else
    {
        HANDLE hEvt = CreateEventA(nullptr, FALSE, FALSE, nullptr);
        SConnection *connDst = wndObj->mConnection;
        CallbackTask *task = new CallbackTask(hEvt);
        task->hwnd = hWnd;
        task->uMsg = Msg;
        task->dwData = dwData;
        task->asyncProc = lpCallBack;
        task->lResult = 0;
        connCur->postCallbackTask(task);
        CallbackReply *reply = new CallbackReply(hEvt, &task->lResult);
        task->Release();
        connDst->postMsg2(bWideChar, hWnd, Msg, wParam, lParam, reply);
        CloseHandle(hEvt);
        return TRUE;
    }
}

BOOL SendMessageCallbackW(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, SENDASYNCPROC lpCallBack, ULONG_PTR dwData)
{
    return _SendMessageCallback(TRUE, hWnd, Msg, wParam, lParam, lpCallBack, dwData);
}

BOOL SendMessageCallbackA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam, SENDASYNCPROC lpCallBack, ULONG_PTR dwData)
{
    return _SendMessageCallback(FALSE, hWnd, Msg, wParam, lParam, lpCallBack, dwData);
}

tid_t GetWindowThreadProcessId(HWND hWnd, LPDWORD lpdwProcessId)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    SConnection *pConn = wndObj->mConnection;
    if (lpdwProcessId)
    {
        *lpdwProcessId = pConn->GetWndProcessId(hWnd);
    }
    return wndObj->tid;
}

BOOL SetForegroundWindow(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    if (!(wndObj->dwStyle & WS_VISIBLE))
        return FALSE;
#if defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM && !defined(SWINX_USE_WAYLAND)
    if (!(wndObj->flags & kMapped))
    { // wait for mapped
        MSG msg;
        DWORD ts1 = GetTickCount();
        DWORD ts2;
        for (;;)
        {
            if (PeekMessage(&msg, 0, 0, 0, PM_REMOVE))
            {
                TranslateMessage(&msg);
                DispatchMessage(&msg);
                if (wndObj->flags & kMapped)
                    break;
            }
            ts2 = GetTickCount();
            if ((ts2 - ts1) > 1500)
                break;
        }
        if (!(wndObj->flags & kMapped))
            return FALSE;
    }
#endif // defined(__linux__) && !defined(__OHOS__)
    wndObj->mConnection->SetForegroundWindow(hWnd);
    return TRUE;
}

HWND GetForegroundWindow()
{
    SConnection *connCur = SConnMgr::instance()->getConnection();
    return connCur->GetForegroundWindow();
}

BOOL BringWindowToTop(HWND hWnd)
{
    SConnection *connCur = SConnMgr::instance()->getConnection();
    return connCur->BringWindowToTop(hWnd);
}

BOOL SetWindowPos(HWND hWnd, HWND hWndInsertAfter, int x, int y, int cx, int cy, UINT uFlags)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        if (!conn)
            return FALSE;
        return conn->MoveWindow(hWnd, x, y, cx, cy);
    }
    WINDOWPOS wndPos;
    wndPos.hwnd = hWnd;
    wndPos.hwndInsertAfter = hWndInsertAfter;
    if (uFlags & SWP_NOMOVE)
    {
        x = wndObj->rc.left;
        y = wndObj->rc.top;
    }
    if (uFlags & SWP_NOSIZE)
    {
        cx = wndObj->rc.right - wndObj->rc.left;
        cy = wndObj->rc.bottom - wndObj->rc.top;
    }
    wndPos.x = x;
    wndPos.y = y;
    wndPos.cx = cx;
    wndPos.cy = cy;
    wndPos.flags = uFlags;
    SendMessage(hWnd, WM_WINDOWPOSCHANGING, 0, (LPARAM)&wndPos);
    SendMessage(hWnd, WM_WINDOWPOSCHANGED, 0, (LPARAM)&wndPos);
    return TRUE;
}

static void onStyleChange(HWND hWnd, WndObj &wndObj, DWORD newStyle)
{
    DWORD dwOldStyle = wndObj->dwStyle;
    wndObj->dwStyle = newStyle;
    // update scrollbar flags.
    DWORD sbflag = 0;
    if (newStyle & WS_VSCROLL)
        sbflag |= SB_VERT;
    if (newStyle & WS_HSCROLL)
        sbflag |= SB_HORZ;
    if (wndObj->showSbFlags != sbflag)
    {
        wndObj->showSbFlags = sbflag;
        InvalidateRect(hWnd, &wndObj->rc, TRUE);
    }
    /* 边框与滚动条都占客户区之外的空间：客户区一变，本窗口与直接子窗口都要重算 */
    SbRefreshWindowClip(hWnd, FALSE);
    SbRefreshChildClips(hWnd);
    wndObj->mConnection->OnStyleChanged(hWnd, wndObj.data(), dwOldStyle, newStyle);
}

static void onExStyleChange(HWND hWnd, WndObj &wndObj, DWORD newExStyle)
{
    DWORD dwOldStyle = wndObj->dwExStyle;
    wndObj->dwExStyle = newExStyle;
    wndObj->mConnection->OnExStyleChanged(hWnd, wndObj.data(), dwOldStyle, newExStyle);
}

static LONG_PTR GetWindowLongSize(HWND hWnd, int nIndex, uint32_t size)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    switch (nIndex)
    {
    case GWL_STYLE:
        return wndObj->dwStyle;
    case GWL_EXSTYLE:
        return wndObj->dwExStyle;
    case GWL_HINSTANCE:
        return (LONG_PTR)wndObj->hInstance;
    case GWL_HWNDPARENT:
        return (LONG_PTR)wndObj->parent;
    case GWL_ID:
        return wndObj->wIDmenu;
    case GWL_USERDATA:
        return wndObj->userdata;
    case GWL_WNDPROC:
        return (LONG_PTR)wndObj->winproc;
    case GWLP_OPAQUE:
        return wndObj->objOpaque;
    default:
        if (nIndex >= 0 && (nIndex + size) <= wndObj->cbWndExtra)
        {
            return get_win_data((char *)wndObj->extra + nIndex, size);
        }
        else
        {
            TRACE("GetWindowLong Error, index =%d\n", nIndex);
        }
    }
    return 0;
}

static LONG_PTR SetWindowLongSize(HWND hWnd, int nIndex, LONG_PTR data, uint32_t size)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    LONG_PTR retval = GetWindowLongSize(hWnd, nIndex, size);
    switch (nIndex)
    {
    case GWL_STYLE:
        onStyleChange(hWnd, wndObj, data);
        break;
    case GWL_EXSTYLE:
        onExStyleChange(hWnd, wndObj, data);
        break;
    case GWL_HINSTANCE:
        wndObj->hInstance = (HINSTANCE)data;
        break;
    case GWL_HWNDPARENT:
        wndObj->parent = (HWND)data;
        break;
    case GWL_ID:
        wndObj->wIDmenu = data;
        break;
    case GWL_USERDATA:
        wndObj->userdata = data;
        break;
    case GWL_WNDPROC:
        wndObj->winproc = (WNDPROC)data;
        break;
    case GWLP_OPAQUE:
        wndObj->objOpaque = data;
        break;
    default:
        if (nIndex >= 0 && (nIndex + size) <= wndObj->cbWndExtra)
        {
            set_win_data(wndObj->extra + nIndex, data, size);
        }
        else
        {
            TRACE("SetWindowLongA Error, index =%d\n", nIndex);
        }
    }
    return retval;
}

LONG GetWindowLongA(HWND hWnd, int nIndex)
{
    return (LONG)GetWindowLongSize(hWnd, nIndex, sizeof(LONG));
}

LONG GetWindowLongW(HWND hWnd, int nIndex)
{
    return (LONG)GetWindowLongSize(hWnd, nIndex, sizeof(LONG));
}

LONG_PTR GetWindowLongPtrA(HWND hWnd, int nIndex)
{
    return GetWindowLongSize(hWnd, nIndex, sizeof(LONG_PTR));
}

LONG_PTR GetWindowLongPtrW(HWND hWnd, int nIndex)
{
    return GetWindowLongSize(hWnd, nIndex, sizeof(LONG_PTR));
}

LONG SetWindowLongA(HWND hWnd, int nIndex, LONG data)
{
    return SetWindowLongSize(hWnd, nIndex, data, sizeof(LONG));
}
LONG SetWindowLongW(HWND hWnd, int nIndex, LONG data)
{
    return SetWindowLongSize(hWnd, nIndex, data, sizeof(LONG));
}

LONG_PTR SetWindowLongPtrA(HWND hWnd, int nIndex, LONG_PTR data)
{
    return SetWindowLongSize(hWnd, nIndex, data, sizeof(LONG_PTR));
}

LONG_PTR SetWindowLongPtrW(HWND hWnd, int nIndex, LONG_PTR data)
{
    return SetWindowLongSize(hWnd, nIndex, data, sizeof(LONG_PTR));
}

extern ULONG_PTR GetClassLongSize(ATOM atom, int nIndex, int sz);
extern ULONG_PTR SetClassLongSize(ATOM atom, int nIndex, ULONG_PTR data, int sz);

DWORD WINAPI GetClassLongA(_In_ HWND hWnd, _In_ int nIndex)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    ATOM atom = wndObj->clsAtom;
    return GetClassLongSize(atom, nIndex, sizeof(DWORD));
}

DWORD
WINAPI
GetClassLongW(_In_ HWND hWnd, _In_ int nIndex)
{
    return GetClassLongA(hWnd, nIndex);
}

DWORD
WINAPI
SetClassLongA(_In_ HWND hWnd, _In_ int nIndex, _In_ LONG dwNewLong)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    ATOM atom = wndObj->clsAtom;
    return SetClassLongSize(atom, nIndex, dwNewLong, sizeof(DWORD));
}

DWORD
WINAPI
SetClassLongW(_In_ HWND hWnd, _In_ int nIndex, _In_ LONG dwNewLong)
{
    return SetClassLongA(hWnd, nIndex, dwNewLong);
}

ULONG_PTR
WINAPI
GetClassLongPtrA(_In_ HWND hWnd, _In_ int nIndex)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    ATOM atom = wndObj->clsAtom;
    return GetClassLongSize(atom, nIndex, sizeof(ULONG_PTR));
}

ULONG_PTR
WINAPI
GetClassLongPtrW(_In_ HWND hWnd, _In_ int nIndex)
{
    return GetClassLongPtrA(hWnd, nIndex);
}

ULONG_PTR
WINAPI
SetClassLongPtrA(_In_ HWND hWnd, _In_ int nIndex, _In_ LONG_PTR dwNewLong)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    ATOM atom = wndObj->clsAtom;
    return SetClassLongSize(atom, nIndex, dwNewLong, sizeof(ULONG_PTR));
}

ULONG_PTR
WINAPI
SetClassLongPtrW(_In_ HWND hWnd, _In_ int nIndex, _In_ LONG_PTR dwNewLong)
{
    return SetClassLongPtrA(hWnd, nIndex, dwNewLong);
}

BOOL CreateCaret(HWND hWnd, HBITMAP hBitmap, int nWidth, int nHeight)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    if (hWnd)
    {
        WndObj wndObj = WndMgr::fromHwnd(hWnd);
        if (!wndObj)
            return FALSE;
        if (wndObj->mConnection != pConn)
            return FALSE;
    }
    return pConn->CreateCaret(hWnd, hBitmap, nWidth, nHeight);
}

BOOL DestroyCaret(VOID)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    const SConnection::CaretInfo *caretInfo = pConn->GetCaretInfo();
    if (caretInfo->hOwner)
    {
        WndObj wndObj = WndMgr::fromHwnd(caretInfo->hOwner);
        if (wndObj && wndObj->bCaretVisible)
        {
            // clear caret
            wndObj->bCaretVisible = FALSE;
            _InvalidCaret(caretInfo->hOwner, wndObj);
        }
    }
    return pConn->DestroyCaret();
}

BOOL HideCaret(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    SConnection *pConn = SConnMgr::instance()->getConnection();
    if (wndObj->mConnection != pConn)
        return FALSE;
    const SConnection::CaretInfo *info = pConn->GetCaretInfo();
    if (!pConn->HideCaret(hWnd))
        return FALSE;
    if (info->nVisible == 0)
    {
        if (wndObj->bCaretVisible)
        {
            // clear old caret
            wndObj->bCaretVisible = FALSE;
            _InvalidCaret(hWnd, wndObj);
        }
    }
    return TRUE;
}

BOOL ShowCaret(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    SConnection *pConn = SConnMgr::instance()->getConnection();
    if (wndObj->mConnection != pConn)
        return FALSE;
    if (!pConn->ShowCaret(hWnd))
        return FALSE;
    if (pConn->GetCaretInfo()->nVisible == 1)
    {
        // auto show caret
        wndObj->bCaretVisible = TRUE;
        _InvalidCaret(hWnd, wndObj);
    }
    return TRUE;
}

BOOL SetCaretPos(int X, int Y)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    const SConnection::CaretInfo *caretInfo = pConn->GetCaretInfo();
    WndObj wndObj = WndMgr::fromHwnd(caretInfo->hOwner);
    if (wndObj && wndObj->bCaretVisible)
    {
        // clear caret
        _InvalidCaret(caretInfo->hOwner, wndObj);
    }
    BOOL ret = pConn->SetCaretPos(X, Y);
    if (ret)
    {
        WndObj wndObj = WndMgr::fromHwnd(caretInfo->hOwner);
        if (wndObj && wndObj->bCaretVisible)
            _InvalidCaret(caretInfo->hOwner, wndObj);
    }
    return ret;
}

BOOL GetCaretPos(LPPOINT lpPoint)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->GetCaretPos(lpPoint);
}

void SetCaretBlinkTime(UINT blinkTime)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    pConn->SetCaretBlinkTime(blinkTime);
}

UINT GetCaretBlinkTime()
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->GetCaretBlinkTime();
}

HWND GetActiveWindow()
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->GetActiveWnd();
}

HWND GetDesktopWindow()
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->GetScreenWindow();
}

BOOL IsWindowEnabled(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    return !(wndObj->dwStyle & WS_DISABLED);
}

BOOL EnableWindow(HWND hWnd, BOOL bEnable)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;

    if (bEnable)
        wndObj->dwStyle &= ~WS_DISABLED;
    else
        wndObj->dwStyle |= WS_DISABLED;
    wndObj->mConnection->EnableWindow(hWnd, bEnable);
    if (!bEnable)
    {
        // restore cursor to default cursor.
        WNDCLASSEXA clsInfo = {};
        GetClassInfoExA(wndObj->hInstance, MAKEINTRESOURCEA(wndObj->clsAtom), &clsInfo);
        if (clsInfo.hCursor)
        {
            wndObj->mConnection->SetCursor(hWnd, clsInfo.hCursor);
        }
    }
    return TRUE;
}

HWND SetActiveWindow(HWND hWnd)
{
    HWND hRet = GetActiveWindow();
    ActiveWindow(hWnd, FALSE, 0, 0);
    return hRet;
}

HWND GetParent(HWND hWnd)
{
    return (HWND)GetWindowLongPtrA(hWnd, GWLP_HWNDPARENT);
}

HWND GetAncestor(HWND hwnd, UINT gaFlags)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->OnGetAncestor(hwnd, gaFlags);
}

HWND SetParent(HWND hWnd, HWND hParent)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    wndObj->mConnection->SetParent(hWnd, wndObj.data(), hParent);
    HWND hOld = (HWND)SetWindowLongPtrA(hWnd, GWLP_HWNDPARENT, (LONG_PTR)hParent);
    /* 换了父窗口：客户区裁剪的基准跟着换 */
    SbRefreshWindowClip(hWnd, FALSE);
    SbRefreshChildClips(hWnd);
    return hOld;
}

BOOL GetCursorPos(LPPOINT ppt)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->GetCursorPos(ppt);
}

HWND WindowFromPoint(POINT pt)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->WindowFromPoint(pt);
}

UINT_PTR SetTimer(HWND hWnd, UINT_PTR nIDEvent, UINT uElapse, TIMERPROC lpTimerFunc)
{
    if (hWnd)
    {
        WndObj wndObj = WndMgr::fromHwnd(hWnd);
        if (!wndObj)
            return 0;
        return wndObj->mConnection->SetTimer(hWnd, nIDEvent, uElapse, lpTimerFunc);
    }
    else
    {
        if (!lpTimerFunc)
            return 0;
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->SetTimer(hWnd, nIDEvent, uElapse, lpTimerFunc);
    }
}

BOOL KillTimer(HWND hWnd, UINT_PTR uIDEvent)
{
    if (hWnd)
    {
        WndObj wndObj = WndMgr::fromHwnd(hWnd);
        if (!wndObj)
            return FALSE;
        return wndObj->mConnection->KillTimer(hWnd, uIDEvent);
    }
    else
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->KillTimer(hWnd, uIDEvent);
    }
}

HWND GetFocus()
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->GetFocus();
}

HWND SetFocus(HWND hWnd)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    HWND oldFocus = conn->GetFocus();
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        HWND hRoot = GetAncestor(hWnd, GA_ROOT);
        if (hRoot)
        {
            DWORD dwExStyle = GetWindowLongA(hRoot, GWL_EXSTYLE);
            if ((dwExStyle & (WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW)) == 0)
            {
                conn->SetFocus(hWnd);
            }
        }
    }
    return oldFocus;
}

HDC BeginPaint(HWND hWnd, PAINTSTRUCT *ps)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    wndObj->AddRef();
    // SLOG_STMW()<<"tagpaint, beginPaint hwnd="<<hWnd;
    // BeginPaint/EndPaint is itself a GetDC/ReleaseDC pair.  Tag *this* GetDC
    // as the one that defers commit; the matching ReleaseDC in EndPaint will
    // restore the count and present the finished frame.
    ps->hdc = GetDCEx(hWnd, nullptr, 0);
    // Win32: the DC returned by BeginPaint is clipped to the update region, so
    // a paint routine can draw unconditionally and GetClipBox()/rcPaint report
    // the dirty rect.  This port used to skip that step, which made
    // GetClipBox() report the whole client area -- SOUI's SHostWnd::OnPrint()
    // ORs that box into rcInvalid, so every present became a full 320x240
    // BitBlt (measured 15.7ms/frame) even though the real invalid region was
    // only ~6k pixels.  ReleaseDC() -> RestoreDC(-1) undoes this clip.
    if (ps->hdc && wndObj->invalid.hRgn)
    {
        RECT rcInvalid;
        if (GetRgnBox(wndObj->invalid.hRgn, &rcInvalid) != NULLREGION)
            ExtSelectClipRgn(ps->hdc, wndObj->invalid.hRgn, RGN_AND);
    }
    GetClipBox(ps->hdc, &ps->rcPaint);
    return ps->hdc;
}

BOOL EndPaint(HWND hWnd, const PAINTSTRUCT *ps)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;

    wndObj->Release();
    // Pairs with BeginPaint's GetDC: RestoreDC() pops the deferring level, so
    // nDeferCommit drops back to zero and this ReleaseDC performs the single
    // commit of the frame.  No flag is poked from here.
    BOOL ret = ReleaseDC(hWnd, ps->hdc);
    // SLOG_STMW()<<"tagpaint, endPaint hwnd="<<hWnd;
    return ret;
}

int GetUpdateRgn(HWND hWnd,                          // handle to window
                 HRGN hRgn,                          // handle to region
                 BOOL bErase __attribute__((unused)) // erase state
)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return ERROR;
    return CombineRgn(hRgn, wndObj->invalid.hRgn, nullptr, RGN_COPY);
}

BOOL UpdateWindow(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj || wndObj->bDestroyed)
        return FALSE;
    if (wndObj->nPainting)
        return FALSE;
    RECT rcBox;
    GetRgnBox(wndObj->invalid.hRgn, &rcBox);
    if (IsRectEmpty(&rcBox))
        return FALSE;
    wndObj->mConnection->updateWindow(hWnd, rcBox);
    return TRUE;
}

BOOL GetClientRect(HWND hWnd, RECT *pRc)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
    {
        // hWnd is owned by other process.
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->GetClientRect(hWnd, pRc);
    }
    *pRc = wndObj->rc;
    OffsetRect(pRc, -pRc->left, -pRc->top);
    if (wndObj->dwStyle & WS_BORDER)
    {
        int cxEdge = GetSystemMetrics(SM_CXEDGE);
        int cyEdge = GetSystemMetrics(SM_CYEDGE);
        pRc->right -= 2 * cxEdge;
        pRc->bottom -= 2 * cyEdge;
    }
    if (wndObj->showSbFlags & SB_VERT)
        pRc->right -= GetSystemMetrics(SM_CXVSCROLL);
    if (wndObj->showSbFlags & SB_HORZ)
        pRc->bottom -= GetSystemMetrics(SM_CYHSCROLL);
    if (pRc->right < 0)
        pRc->right = 0;
    if (pRc->bottom < 0)
        pRc->bottom = 0;
    return TRUE;
}

static BOOL _GetWndRect(HWND hWnd, RECT *rc)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        *rc = wndObj->rc;
        return TRUE;
    }
    else
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->GetClientRect(hWnd, rc);
    }
}

BOOL GetWindowRect(HWND hWnd, RECT *rc)
{
    if (!_GetWndRect(hWnd, rc))
        return FALSE;

    for (;;)
    {
        if (!(GetWindowLongA(hWnd, GWL_STYLE) & WS_CHILD))
            break;
        hWnd = GetParent(hWnd);
        if (!hWnd)
            break;
        RECT rcParent;
        if (!_GetWndRect(hWnd, &rcParent))
            break;
        OffsetRect(rc, rcParent.left, rcParent.top);
    }
    return TRUE;
}

static int GetScrollBarPartState(const ScrollBar *sb, int iPart)
{
    int nState = sb->nState;
    if (iPart == sb->iHitTest)
    {
        nState = sb->bDraging ? BuiltinImage::St_Push : BuiltinImage::St_Hover;
    }
    return nState;
}

static BYTE GetScrollBarPartAlpha(const ScrollBar *sb __attribute__((unused)), int iPart __attribute__((unused)))
{
    BYTE byApha = 0xff;
    return byApha; // todo:hjx
}

/* 非客户区绘制实现体（WM_PRINT + PRF_NONCLIENT 的处理器，定义在本文件后面）。
   OnNcPaint 直接调它，不再绕 SendMessage(WM_PRINT)——原因见 OnNcPaint 里的说明。 */
static LRESULT handlePrint(HWND hWnd, WPARAM wp, LPARAM lp);

static void OnNcPaint(HWND hWnd, WPARAM wp, LPARAM lp __attribute__((unused)))
{
    // draw scrollbar and border
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return;
    HRGN hrgn = (HRGN)wp;
    RECT rcWnd = wndObj->rc;
    OffsetRect(&rcWnd, -rcWnd.left, -rcWnd.top);
    int cxEdge = GetSystemMetrics(SM_CXBORDER);
    int cyEdge = GetSystemMetrics(SM_CYBORDER);
    if (wndObj->dwStyle & WS_BORDER)
    {
        InflateRect(&rcWnd, -cxEdge, -cyEdge);
    }
    if ((int)wp <= 1)
    {
        // redraw all nonclient area
        hrgn = CreateRectRgnIndirect(&rcWnd);
    }
    {
        HDC hdc = GetDCEx(hWnd, hrgn, DCX_WINDOW | DCX_INTERSECTRGN);
        handlePrint(hWnd, (WPARAM)hdc, PRF_NONCLIENT);
        ReleaseDC(hWnd, hdc);
    }
    if ((int)wp <= 1)
    {
        DeleteObject(hrgn);
    }
}

static LRESULT handleNcLbuttonDown(HWND hWnd, WPARAM wp __attribute__((unused)), LPARAM lp)
{
#ifdef __ANDROID__
    return 0;
#endif //__ANDROID__
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    assert(wndObj);
    RECT rcSbHorz, rcSbVert;
    GetScrollBarRect(hWnd, SB_HORZ, &rcSbHorz);
    GetScrollBarRect(hWnd, SB_VERT, &rcSbVert);
    POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    ScrollBar *sb = nullptr;
    BOOL bVert = TRUE;
    RECT *pRcAll = &rcSbVert;
    if (PtInRect(&rcSbVert, pt))
        sb = &wndObj->sbVert;
    else if (PtInRect(&rcSbHorz, pt))
        sb = &wndObj->sbHorz, bVert = FALSE, pRcAll = &rcSbHorz;
    if (!sb)
        return 0;
    int iPart = ScrollBarHitTest(bVert, sb, pRcAll, pt);
    if (iPart == -1)
        return 0;
    SetCapture(hWnd);
    sb->bDraging = TRUE;
    sb->nState = BuiltinImage::St_Push;
    sb->iHitTest = iPart;
    POINT ptStart = pt;
    int pos = sb->nPos;
    RECT rcPart = GetScrollBarPartRect(bVert, sb, iPart, pRcAll);
    RECT rcRail = GetScrollBarPartRect(bVert, sb, SB_RAIL, pRcAll);
    int railLen = bVert ? (rcRail.bottom - rcRail.top) : (rcRail.right - rcRail.left);
    InvalidateRect(hWnd, &rcPart, TRUE);
    if (iPart != SB_THUMBTRACK)
    {
        InvalidateRect(hWnd, &rcRail, TRUE);
        SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, iPart, 0);
        SetTimer(hWnd, TIMER_STARTAUTOSCROLL, SPAN_STARTAUTOSCROLL, NULL);
    }
    else
    {
        sb->nTrackPos = pos;
        SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(SB_THUMBTRACK, pos), 0);
    }
    // wait for lbuttonup msg
    for (;;)
    {
        MSG msg = {};
        WaitMessage();
        if (!PeekMessage(&msg, 0, 0, 0, PM_NOREMOVE))
            continue;
        if (msg.message == WM_QUIT)
            break;
        PeekMessage(&msg, 0, 0, 0, PM_REMOVE);
        if (msg.message == WM_CANCELMODE)
            break;
        if (CallMsgFilter(&msg, MSGF_SCROLLBAR))
            continue;

        if (msg.message == WM_LBUTTONUP)
        {
            pt = { GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam) };
            break;
        }
        if (msg.hwnd == hWnd && msg.message == WM_TIMER)
        {
            if (msg.wParam == (WPARAM)TIMER_STARTAUTOSCROLL)
            {
                KillTimer(hWnd, TIMER_STARTAUTOSCROLL);
                SetTimer(hWnd, TIMER_AUTOSCROLL, SPAN_AUTOSCROLL, NULL);
            }
            else if (msg.wParam == (WPARAM)TIMER_AUTOSCROLL)
            {
                POINT pt;
                GetCursorPos(&pt);
                ScreenToClient(hWnd, &pt);
                RECT rcPart = GetScrollBarPartRect(bVert, sb, iPart, pRcAll);
                if (PtInRect(&rcPart, pt))
                {
                    SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, iPart, 0);
                    RECT rcRail = GetScrollBarPartRect(bVert, sb, SB_RAIL, pRcAll);
                    InvalidateRect(hWnd, &rcRail, TRUE);
                }
            }
        }
        else if (msg.hwnd == hWnd && msg.message == WM_MOUSEMOVE)
        {
            POINT pt = { GET_X_LPARAM(msg.lParam), GET_Y_LPARAM(msg.lParam) };

            int iHitTest = ScrollBarHitTest(bVert, sb, pRcAll, pt);
            if (sb->iHitTest != iHitTest)
            {
                if (sb->iHitTest != -1)
                {
                    RECT rc = GetScrollBarPartRect(bVert, sb, sb->iHitTest, pRcAll);
                    InvalidateRect(hWnd, &rc, TRUE);
                }
                sb->iHitTest = iHitTest;
                if (sb->iHitTest != -1)
                {
                    RECT rc = GetScrollBarPartRect(bVert, sb, sb->iHitTest, pRcAll);
                    InvalidateRect(hWnd, &rc, TRUE);
                }
            }
            if (iPart == SB_THUMBTRACK)
            {
                // drag scrollbar.
                int diff = bVert ? (pt.y - ptStart.y) : (pt.x - ptStart.x);
                RECT rcThumb = GetScrollBarPartRect(bVert, sb, SB_THUMBTRACK, pRcAll);
                int nThumbLen = bVert ? (rcThumb.bottom - rcThumb.top) : (rcThumb.right - rcThumb.left);
                int nEmptyHei = railLen - nThumbLen;
                int nSlide = (int)((nEmptyHei == 0) ? 0 : (diff * (__int64)(sb->nMax - sb->nMin - sb->nPage + 1) / nEmptyHei));
                int nNewTrackPos = pos + nSlide;
                if (nNewTrackPos < sb->nMin)
                {
                    nNewTrackPos = sb->nMin;
                }
                else if (nNewTrackPos > (int)(sb->nMax - sb->nPage + 1))
                {
                    nNewTrackPos = sb->nMax - sb->nPage + 1;
                }
                sb->nTrackPos = nNewTrackPos;
                InvalidateRect(hWnd, &rcRail, TRUE);
                SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(SB_THUMBTRACK, nNewTrackPos), 0);
            }
        }
        else
        {
            TranslateMessage(&msg);
            DispatchMessage(&msg);
        }
    }
    ReleaseCapture();

    if (iPart != SB_THUMBTRACK)
    {
        KillTimer(hWnd, TIMER_STARTAUTOSCROLL);
        KillTimer(hWnd, TIMER_AUTOSCROLL);
    }
    else
    {
        SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(SB_THUMBPOSITION, sb->nTrackPos), 0);
        SendMessageA(hWnd, bVert ? WM_VSCROLL : WM_HSCROLL, MAKEWPARAM(SB_ENDSCROLL, 0), 0);
        sb->nTrackPos = -1;
        InvalidateRect(hWnd, &rcRail, TRUE);
    }
    sb->iHitTest = -1;
    sb->bDraging = FALSE;

    SendMessageA(hWnd, WM_MOUSEMOVE, 0, MAKELPARAM(pt.x, pt.y));

    return 0;
}

static LRESULT handlePrintClient(HWND hWnd, WPARAM wp, LPARAM lp)
{
    if (lp & PRF_CHECKVISIBLE && !IsWindowVisible(hWnd))
        return 0;
    HDC hdc = (HDC)wp;
    if (lp & PRF_CLIENT)
    {
        WndObj wndObj = WndMgr::fromHwnd(hWnd);
        RECT rcClient;
        GetClientRect(hWnd, &rcClient);
        DrawTextA(hdc, wndObj->title.c_str(), wndObj->title.length(), &rcClient, DT_SINGLELINE | DT_VCENTER | DT_CENTER);
    }
    return 1;
}

static LRESULT handlePrint(HWND hWnd, WPARAM wp, LPARAM lp)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    assert(wndObj);
    if (lp & PRF_CHECKVISIBLE && !IsWindowVisible(hWnd))
        return 0;
    HDC hdc = (HDC)wp;

    if (lp & PRF_CLIENT)
    {
        SendMessageA(hWnd, WM_PRINTCLIENT, wp, PRF_CLIENT);
    }
    if (lp & PRF_NONCLIENT)
    {
        int cxEdge = GetSystemMetrics(SM_CXBORDER);
        int cyEdge = GetSystemMetrics(SM_CYBORDER);

        RECT rcWnd;
        GetWindowRect(hWnd, &rcWnd);
        BuiltinImage *imgs = BuiltinImage::instance();
        {
            // draw scrollbar
            HRGN hrgn = CreateRectRgn(0, 0, 0, 0);
            GetClipRgn(hdc, hrgn);
            RECT rcSb;
            if (GetScrollBarRect(hWnd, SB_VERT, &rcSb) && RectInRegion(hrgn, &rcSb))
            {
                ScrollBar &sb = wndObj->sbVert;
                HDC memdc = CreateCompatibleDC(hdc);
                HBITMAP bmp = CreateCompatibleBitmap(memdc, rcSb.right - rcSb.left, rcSb.bottom - rcSb.top);
                HGDIOBJ oldBmp = SelectObject(memdc, bmp);
                SetViewportOrgEx(memdc, -rcSb.left, -rcSb.top, NULL);
                FillRect(memdc, &rcSb, (HBRUSH)GetStockObject(WHITE_BRUSH)); // init alpha channel to 255
                {
                    RECT rc = GetScrollBarPartRect(TRUE, &sb, SB_LINELEFT, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_LINELEFT);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_LINELEFT);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Line_Up, TRUE, st, &rc, byAlpha);
                }
                {
                    RECT rc = GetScrollBarPartRect(TRUE, &sb, SB_RAIL, &rcSb);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Rail, TRUE, BuiltinImage::St_Normal, &rc, 0xFF);
                }
                {
                    RECT rc = GetScrollBarPartRect(TRUE, &sb, SB_THUMBTRACK, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_THUMBTRACK);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_THUMBTRACK);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Thumb, TRUE, st, &rc, byAlpha);
                }
                {
                    RECT rc = GetScrollBarPartRect(TRUE, &sb, SB_LINEDOWN, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_LINEDOWN);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_LINEDOWN);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Line_Down, TRUE, st, &rc, byAlpha);
                }
                BitBlt(hdc, rcSb.left, rcSb.top, rcSb.right - rcSb.left, rcSb.bottom - rcSb.top, memdc, rcSb.left, rcSb.top, SRCCOPY);
                SelectObject(memdc, oldBmp);
                DeleteDC(memdc);
                DeleteObject(bmp);
            }
            if (GetScrollBarRect(hWnd, SB_HORZ, &rcSb) && RectInRegion(hrgn, &rcSb))
            {
                ScrollBar &sb = wndObj->sbHorz;
                HDC memdc = CreateCompatibleDC(hdc);
                HBITMAP bmp = CreateCompatibleBitmap(memdc, rcSb.right - rcSb.left, rcSb.bottom - rcSb.top);
                HGDIOBJ oldBmp = SelectObject(memdc, bmp);
                SetViewportOrgEx(memdc, -rcSb.left, -rcSb.top, NULL);
                FillRect(memdc, &rcSb, (HBRUSH)GetStockObject(BLACK_BRUSH)); // init alpha channel to 255
                {
                    RECT rc = GetScrollBarPartRect(FALSE, &sb, SB_LINELEFT, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_LINELEFT);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_LINELEFT);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Line_Up, FALSE, st, &rc, byAlpha);
                }
                {
                    RECT rc = GetScrollBarPartRect(FALSE, &sb, SB_RAIL, &rcSb);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Rail, FALSE, BuiltinImage::St_Normal, &rc, 0xFF);
                }
                {
                    RECT rc = GetScrollBarPartRect(FALSE, &sb, SB_THUMBTRACK, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_THUMBTRACK);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_THUMBTRACK);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Thumb, FALSE, st, &rc, byAlpha);
                }
                {
                    RECT rc = GetScrollBarPartRect(FALSE, &sb, SB_LINEDOWN, &rcSb);
                    int st = GetScrollBarPartState(&sb, SB_LINEDOWN);
                    BYTE byAlpha = GetScrollBarPartAlpha(&sb, SB_LINEDOWN);
                    imgs->drawScrollbarState(memdc, BuiltinImage::Sb_Line_Down, FALSE, st, &rc, byAlpha);
                }
                BitBlt(hdc, rcSb.left, rcSb.top, rcSb.right - rcSb.left, rcSb.bottom - rcSb.top, memdc, rcSb.left, rcSb.top, SRCCOPY);
                SelectObject(memdc, oldBmp);
                DeleteDC(memdc);
                DeleteObject(bmp);
            }
            if ((wndObj->showSbFlags & SB_BOTH) == SB_BOTH)
            {
                rcWnd.left = rcWnd.right - GetSystemMetrics(SM_CXVSCROLL);
                rcWnd.top = rcWnd.bottom - GetSystemMetrics(SM_CYHSCROLL);
                imgs->drawScrollbarState(hdc, (wndObj->dwStyle & WS_CHILD) ? (BuiltinImage::Sb_Triangle + 3) : BuiltinImage::Sb_Triangle, FALSE, BuiltinImage::St_Normal, &rcWnd, 0xff);
            }
            DeleteObject(hrgn);
        }
        if (wndObj->dwStyle & WS_BORDER)
        {
            // draw border
            int nSave = SaveDC(hdc);
            RECT rcNoBorder = rcWnd;
            InflateRect(&rcNoBorder, -cxEdge, -cyEdge);
            ExcludeClipRect(hdc, rcNoBorder.left, rcNoBorder.top, rcNoBorder.right, rcNoBorder.bottom);
            HBRUSH hbr = GetSysColorBrush(COLOR_WINDOWFRAME);
            FillRect(hdc, &rcWnd, hbr);
            RestoreDC(hdc, nSave);
        }
    }
    if (lp & PRF_CHILDREN)
    {
        HWND hChild = GetWindow(hWnd, GW_CHILD);
        while (hChild)
        {
            RECT rcChild;
            GetWindowRect(hChild, &rcChild);
            MapWindowPoints(0, hWnd, (LPPOINT)&rcChild, 2);
            OffsetViewportOrgEx(wndObj->hdc, -rcChild.left, -rcChild.top, NULL);
            SendMessage(hChild, WM_PRINT, wp, lp);
            OffsetViewportOrgEx(wndObj->hdc, rcChild.left, rcChild.top, NULL);
            hChild = GetWindow(hChild, GW_HWNDNEXT);
        }
    }
    return lp;
}

static LRESULT handleSetFont(HWND hWnd, WPARAM wp, LPARAM lp)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    assert(wndObj);
    HFONT hFont = (HFONT)wp;
    BOOL bRedraw = LOWORD(lp);
    if (hFont)
    {
        SelectObject(wndObj->hdc, hFont);
    }
    else
    {
        SelectObject(wndObj->hdc, GetStockObject(SYSTEM_FONT));
    }
    if (bRedraw)
    {
        InvalidateRect(hWnd, nullptr, TRUE);
    }
    return TRUE;
}

static LRESULT handleInputLanguageChangeRequest(HWND hWnd, WPARAM wp __attribute__((unused)), LPARAM lp)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    assert(wndObj);
    wndObj->mConnection->ActivateKeyboardLayout((HKL)lp);
    return 1;
}

static LRESULT handleInputLangage(HWND hWnd, WPARAM wp, LPARAM lp)
{
    HWND hChild = GetWindow(hWnd, GW_CHILD);
    while (hChild)
    {
        SendMessageA(hWnd, WM_INPUTLANGCHANGE, wp, lp);
        hChild = GetWindow(hChild, GW_HWNDNEXT);
    }
    return 1;
}

static HBRUSH DEFWND_ControlColor(HDC hDC, UINT ctlType)
{
    if (ctlType == CTLCOLOR_SCROLLBAR)
    {
        HBRUSH hb = GetSysColorBrush(COLOR_SCROLLBAR);
        COLORREF bk = GetSysColor(COLOR_3DHILIGHT);
        SetTextColor(hDC, GetSysColor(COLOR_3DFACE));
        SetBkColor(hDC, bk);
        return hb;
    }

    SetTextColor(hDC, GetSysColor(COLOR_WINDOWTEXT));

    if ((ctlType == CTLCOLOR_EDIT) || (ctlType == CTLCOLOR_LISTBOX))
        SetBkColor(hDC, GetSysColor(COLOR_WINDOW));
    else
    {
        SetBkColor(hDC, GetSysColor(COLOR_3DFACE));
        return GetSysColorBrush(COLOR_3DFACE);
    }
    return GetSysColorBrush(COLOR_WINDOW);
}

static LRESULT OnSetWindowText(HWND hWnd, WndObj &wndObj, WPARAM wp __attribute__((unused)), LPARAM lp)
{
    return wndObj->mConnection->OnSetWindowText(hWnd, wndObj.data(), (LPCSTR)lp);
}

LRESULT OnMsgW2A(HWND hWnd, WndObj &wndObj, WPARAM wp, LPARAM lp)
{
    MSG *msg = (MSG *)lp;
    LRESULT ret = 0;
    if (IsWindowUnicode(hWnd))
        return CallWindowProcPriv(wndObj->winproc, hWnd, msg->message, msg->wParam, msg->lParam);

    switch (msg->message)
    {
    case WM_GETTEXTLENGTH:
        ret = MultiByteToWideChar(CP_UTF8, 0, wndObj->title.c_str(), wndObj->title.length(), nullptr, 0);
        break;
    case WM_GETTEXT:
    {
        int len = MultiByteToWideChar(CP_UTF8, 0, wndObj->title.c_str(), wndObj->title.length(), nullptr, 0);
        if ((int)wp < len)
            ret = 0;
        else
        {
            LPWSTR buf = (LPWSTR)lp;
            MultiByteToWideChar(CP_UTF8, 0, wndObj->title.c_str(), wndObj->title.length(), buf, len);
            if ((int)wp > len)
                buf[len] = 0;
            ret = len;
        }
    }
    break;
    case WM_SETTEXT:
    {
        std::string str;
        tostring((LPCWSTR)lp, -1, str);
        ret = CallWindowProcPriv(wndObj->winproc, hWnd, msg->message, 0, (LPARAM)str.c_str());
    }
    break;
    default:
        ret = CallWindowProcPriv(wndObj->winproc, hWnd, msg->message, msg->wParam, msg->lParam);
        break;
    }
    return ret;
}

static void UpdateScroll(HWND hWnd, WndObj &wndObj __attribute__((unused)), BOOL bVert, ScrollBar &sb, RECT &rcSb, int htSb)
{
    if (htSb != sb.iHitTest)
    {
        if (htSb != -1)
        {
            RECT rcPart = GetScrollBarPartRect(bVert, &sb, htSb, &rcSb);
            InvalidateRect(hWnd, &rcPart, TRUE);
        }
        if (sb.iHitTest != -1)
        {
            RECT rcPart = GetScrollBarPartRect(bVert, &sb, sb.iHitTest, &rcSb);
            InvalidateRect(hWnd, &rcPart, TRUE);
        }
        sb.iHitTest = htSb;
    }
}

static LRESULT OnNcMouseHover(HWND hWnd, WndObj &wndObj, WPARAM wp __attribute__((unused)), LPARAM lp)
{
    POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    MapWindowPoints(0, hWnd, &pt, 1);
    if (wndObj->dwStyle & WS_VSCROLL)
    {
        RECT rcSb;
        GetScrollBarRect(hWnd, SB_VERT, &rcSb);
        ScrollBar &sb = wndObj->sbVert;
        int htSb = ScrollBarHitTest(TRUE, &sb, &rcSb, pt);
        UpdateScroll(hWnd, wndObj, TRUE, sb, rcSb, htSb);
    }
    if (wndObj->dwStyle & WS_HSCROLL)
    {
        RECT rcSb;
        GetScrollBarRect(hWnd, SB_HORZ, &rcSb);
        ScrollBar &sb = wndObj->sbHorz;
        int htSb = ScrollBarHitTest(FALSE, &sb, &rcSb, pt);
        UpdateScroll(hWnd, wndObj, FALSE, sb, rcSb, htSb);
    }
    return 0;
}

static LRESULT OnNcMouseLeave(HWND hWnd, WndObj &wndObj, WPARAM wp __attribute__((unused)), LPARAM lp __attribute__((unused)))
{
    if (wndObj->dwStyle & WS_VSCROLL)
    {
        RECT rcSb;
        GetScrollBarRect(hWnd, SB_VERT, &rcSb);
        ScrollBar &sb = wndObj->sbVert;
        UpdateScroll(hWnd, wndObj, TRUE, sb, rcSb, -1);
    }
    if (wndObj->dwStyle & WS_HSCROLL)
    {
        RECT rcSb;
        GetScrollBarRect(hWnd, SB_HORZ, &rcSb);
        ScrollBar &sb = wndObj->sbHorz;
        UpdateScroll(hWnd, wndObj, FALSE, sb, rcSb, -1);
    }
    return 0;
}

static LRESULT OnNcHitTest(HWND hWnd, WndObj &wndObj, WPARAM wp __attribute__((unused)), LPARAM lp)
{
    POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };

    /* 客户区原点在屏幕上的位置。滚动条矩形由 GetScrollBarRect 以**客户区坐标**给出，
       换算必须用同一口径（ClientToScreen 会把 WS_BORDER 的 SM_CXEDGE 偏移算进去）；
       原先用的 MapWindowPoints 基于 GetWindowRect（窗口坐标），带边框的窗口会整体偏
       SM_CXEDGE，滚动条靠边的 1px 会误判到客户区。 */
    POINT ptClientOrg = { 0, 0 };
    ClientToScreen(hWnd, &ptClientOrg);

    /* 滚动条在**非客户区**，必须先于客户区判断：Win32 的 DefWindowProc 也是这个顺序。
       否则一旦客户区矩形算大了（或滚动条与客户区边界有 1px 缝），滚动条区域就会被
       判成 HTCLIENT ⇒ 光标/悬停高亮/拖动全交给 app，而 app 只按客户区语义给光标。 */
    RECT rcSb;
    if ((wndObj->dwStyle & WS_HSCROLL) && GetScrollBarRect(hWnd, SB_HORZ, &rcSb))
    {
        OffsetRect(&rcSb, ptClientOrg.x, ptClientOrg.y);
        if (PtInRect(&rcSb, pt))
            return HTHSCROLL;
    }
    if ((wndObj->dwStyle & WS_VSCROLL) && GetScrollBarRect(hWnd, SB_VERT, &rcSb))
    {
        OffsetRect(&rcSb, ptClientOrg.x, ptClientOrg.y);
        if (PtInRect(&rcSb, pt))
            return HTVSCROLL;
    }

    RECT rc;
    GetClientRect(hWnd, &rc);
    int wid = rc.right - rc.left;
    int hei = rc.bottom - rc.top;
    rc.left = ptClientOrg.x;
    rc.top = ptClientOrg.y;
    rc.right = rc.left + wid;
    rc.bottom = rc.top + hei;
    if (PtInRect(&rc, pt))
        return HTCLIENT;

    return HTBORDER;
}

static LRESULT OnNcCreate(HWND hWnd, WndObj &wndObj, WPARAM wp, LPARAM lp)
{
    CREATESTRUCT *cs = (CREATESTRUCT *)lp;
    OnSetWindowText(hWnd, wndObj, wp, (LPARAM)cs->lpszName);
    return TRUE;
}

LRESULT DefWindowProc(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return -1;
    switch (msg)
    {
    case WM_MSG_W2A:
        return OnMsgW2A(hWnd, wndObj, wp, lp);
    case WM_NCCREATE:
        return OnNcCreate(hWnd, wndObj, wp, lp);
    case WM_SETTEXT:
        return OnSetWindowText(hWnd, wndObj, wp, lp);
    case WM_GETTEXTLENGTH:
        return wndObj->title.length();
    case WM_NCHITTEST:
        return OnNcHitTest(hWnd, wndObj, wp, lp);
    case WM_NCMOUSEMOVE:
    case WM_NCMOUSEHOVER:
        return OnNcMouseHover(hWnd, wndObj, wp, lp);
    case WM_NCMOUSELEAVE:
        return OnNcMouseLeave(hWnd, wndObj, wp, lp);
    case WM_CTLCOLORMSGBOX:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
    case WM_CTLCOLORBTN:
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORSCROLLBAR:
        return (LRESULT)DEFWND_ControlColor((HDC)wp, msg - WM_CTLCOLORMSGBOX);
    case WM_CTLCOLOR:
        return (LRESULT)DEFWND_ControlColor((HDC)wp, HIWORD(lp));
    case WM_INPUTLANGCHANGEREQUEST:
        return handleInputLanguageChangeRequest(hWnd, wp, lp);
    case WM_INPUTLANGCHANGE:
        return handleInputLangage(hWnd, wp, lp);
    case WM_SETFONT:
        return handleSetFont(hWnd, wp, lp);
    case WM_PRINT:
        return handlePrint(hWnd, wp, lp);
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK:
        return handleNcLbuttonDown(hWnd, wp, lp);
    case WM_SETICON:
    {
        if (wp == ICON_SMALL)
        {
            HICON ret = wndObj->iconSmall;
            wndObj->iconSmall = (HICON)lp;
            wndObj->mConnection->UpdateWindowIcon(hWnd, wndObj.data());
            return (LRESULT)ret;
        }
        else if (wp == ICON_BIG)
        {
            HICON ret = wndObj->iconBig;
            wndObj->iconBig = (HICON)lp;
            wndObj->mConnection->UpdateWindowIcon(hWnd, wndObj.data());
            return (LRESULT)ret;
        }
        break;
    }
    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hWnd, &ps);
        handlePrintClient(hWnd, (WPARAM)hdc, PRF_CLIENT);
        EndPaint(hWnd, &ps);
    }
    break;
    case WM_PRINTCLIENT:
        return handlePrintClient(hWnd, wp, lp);
    case WM_ERASEBKGND:
    {
        WNDCLASSEXA info = {};
        // GetClassInfoEx return the atom value instead an bool
        ATOM clsAtom = GetClassInfoExA(wndObj->hInstance, MAKEINTRESOURCEA(wndObj->clsAtom), &info);
        if (clsAtom && info.hbrBackground)
        {
            RECT rc;
            GetClientRect(hWnd, &rc);
            FillRect((HDC)wp, &rc, info.hbrBackground);
        }
    }
    break;
    case WM_GETMINMAXINFO:
        return -1; // not handle
    case WM_SYSCOMMAND:
    {
        WORD action = wp & 0xfff0;
        switch (action)
        {
        case SC_MOVE:
            if ((wp & 0x0f) == HTCAPTION)
            {
                HCURSOR oldCursor = SetCursor(LoadCursor(wndObj->hInstance, IDC_SIZE));
                HandleNcTestCode(hWnd, HTCAPTION);
                SetCursor(oldCursor);
            }
            break;
        case SC_MINIMIZE:
        case SC_MAXIMIZE:
        case SC_RESTORE:
        case SC_FULLSCREEN: // swinx 扩展：macOS 原生全屏（新桌面/Space）
            wndObj->mConnection->SendSysCommand(hWnd, action);
            break;
        case SC_CLOSE:
            SendMessage(hWnd, WM_CLOSE, 0, 0);
            break;
        }
    }
    break;
    case WM_CLOSE:
        DestroyWindow(hWnd);
        break;
    case WM_WINDOWPOSCHANGING:
    {
        WINDOWPOS *lpWndPos = (WINDOWPOS *)lp;
        if (!(lpWndPos->flags & (SWP_NOSIZE | SWP_NOMOVE)))
        {
            MINMAXINFO info = {};
            info.ptMaxPosition.x = 10000;
            info.ptMaxPosition.y = 10000;
            if (0 == SendMessage(hWnd, WM_GETMINMAXINFO, 0, (LPARAM)&info))
            {
                if (lpWndPos->cx > info.ptMaxTrackSize.x)
                    lpWndPos->cx = info.ptMaxTrackSize.x;
                if (lpWndPos->cx < info.ptMinTrackSize.x)
                    lpWndPos->cx = info.ptMinTrackSize.x;

                if (lpWndPos->cy > info.ptMaxTrackSize.y)
                    lpWndPos->cy = info.ptMaxTrackSize.y;
                if (lpWndPos->cy < info.ptMinTrackSize.y)
                    lpWndPos->cy = info.ptMinTrackSize.y;

                if (lpWndPos->x > info.ptMaxPosition.x)
                    lpWndPos->x = info.ptMaxPosition.x;
                if (lpWndPos->y > info.ptMaxPosition.y)
                    lpWndPos->y = info.ptMaxPosition.y;
            }
        }
    }
    break;
    case WM_WINDOWPOSCHANGED:
    {
        WINDOWPOS &wndPos = *(WINDOWPOS *)lp;
        RECT &rc = wndObj->rc;
        if (!(wndPos.flags & SWP_NOMOVE))
        {
            // 位置/尺寸策略下沉到平台层（各平台 SConnection）：
            // Cocoa 的 windowDidMove 异步回写缓存不可靠，位置恒下发；其它平台缓存可信可短路。
            if (wndObj->mConnection->NeedApplyWindowPos(hWnd, wndPos.x, wndPos.y, rc))
                wndObj->mConnection->SetWindowPos(hWnd, wndPos.x, wndPos.y);
            SendMessage(hWnd, WM_MOVE, 0, MAKELPARAM(wndPos.x, wndPos.y));
        }
        if (!(wndPos.flags & SWP_NOSIZE))
        {
            int cx = wndPos.cx, cy = wndPos.cy;
            // 平台可规范化尺寸（OHOS 的 0x0 clamp 到 1x1）或整体拦截（Cocoa 的 0x0）。
            if (wndObj->mConnection->NeedApplyWindowSize(hWnd, cx, cy, rc))
            {
                wndObj->mConnection->SetWindowSize(hWnd, cx, cy);
            }
            SendMessage(hWnd, WM_SIZE, 0, MAKELPARAM(wndPos.cx,wndPos.cy));
        }
        if (!(wndPos.flags & SWP_NOZORDER))
        {
            wndObj->mConnection->SetZOrder(hWnd, wndObj.data(), wndPos.hwndInsertAfter);
        }
        int showCmd = -1;
        if (wndPos.flags & SWP_SHOWWINDOW)
        {
            if (wndPos.flags & SWP_NOACTIVATE)
                showCmd = SW_SHOWNOACTIVATE;
            else
                showCmd = SW_SHOW;
        }
        else if (wndPos.flags & SWP_HIDEWINDOW)
        {
            showCmd = SW_HIDE;
        }
        if (showCmd != -1)
            ShowWindow(wndPos.hwnd, showCmd);
        /* 位置/尺寸变了：本窗口相对父窗口的可行区域、以及直接子窗口相对本窗口的
           可行区域都要重算 */
        SbRefreshWindowClip(hWnd, FALSE);
        SbRefreshChildClips(hWnd);
        if (!(wndPos.flags & SWP_NOREDRAW))
        {
            InvalidateRect(hWnd, nullptr, TRUE);
        }
    }
    break;
    case WM_NCPAINT:
    {
        OnNcPaint(hWnd, wp, lp);
        break;
    }
    case WM_MOUSEACTIVATE:
    {
        if (wndObj->dwExStyle & WS_EX_NOACTIVATE)
            return MA_NOACTIVATE;
        if (wndObj->dwStyle & WS_DISABLED)
            return MA_NOACTIVATE;
        return MA_ACTIVATE;
    }
    case UM_MAPNOTIFY:
        // SLOG_STMI() << "UM_MAPNOTIFY,wp=" << wp<<" hWnd=" << hWnd;
        if (wp)
            wndObj->flags |= kMapped;
        else
            wndObj->flags &= ~kMapped;
        if (wp && wndObj->byAlpha != 0xff)
        {
            Sleep(50); // todo: fix it later.
            wndObj->mConnection->SetWindowOpacity(hWnd, wndObj->byAlpha);
        }
        return 0;
    case UM_SHOWWINDOW:
    {
        int nCmdShow = (int)wp;
        /* 用 SWinx 自己维护的 WS_VISIBLE 逻辑位判断，而不是 IsWindowVisible 查到的
         * 系统状态：macOS 上 orderOut 是异步的，刚 ShowWindow(SW_HIDE) 之后
         * NSWindow 仍然报告 isVisible=YES，若据此判定"已经可见"就会把紧随其后的
         * 显示请求整个丢掉。典型症状是提示框先清空内容隐藏、200ms 后按新内容弹出时
         * 第一次必然不现身，要等第二次 ShowWindow 才出来。WS_VISIBLE 由
         * SetWindowVisible 同步维护，不受异步影响。 */
        BOOL bVisible = (wndObj->dwStyle & WS_VISIBLE) != 0;
        BOOL bNew = nCmdShow == SW_SHOW || nCmdShow == SW_SHOWNOACTIVATE || nCmdShow == SW_SHOWNORMAL || nCmdShow == SW_SHOWNA || nCmdShow == SW_MAXIMIZE || nCmdShow == SW_MINIMIZE || nCmdShow == SW_RESTORE;
        if (bVisible != bNew)
        {
            wndObj->mConnection->SetWindowVisible(hWnd, wndObj.data(), bNew, nCmdShow);
            SendMessage(hWnd, WM_SHOWWINDOW, bNew, 0);
        }
        if (nCmdShow == SW_MAXIMIZE)
        {
            SendMessage(hWnd, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
        }
        else if (nCmdShow == SW_MINIMIZE)
        {
            SendMessage(hWnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        }
        else if (nCmdShow == SW_RESTORE)
        {
            SendMessage(hWnd, WM_SYSCOMMAND, SC_RESTORE, 0);
        }
        /* 隐藏期间不必管裁剪，重新显示时要把裁剪补上 */
        SbRefreshWindowClip(hWnd, FALSE);
        SbRefreshChildClips(hWnd);
        return TRUE;
    }
    case WM_RBUTTONUP:
    {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ClientToScreen(hWnd, &pt);
        LPARAM lp2 = MAKELPARAM(pt.x, pt.y);
        SendMessageA(hWnd, WM_CONTEXTMENU, 0, lp2);
    }
    break;
    case WM_CONTEXTMENU:
    {
        if (GetWindowLongPtr(hWnd, GWL_STYLE) & WS_CHILD)
        {
            HWND hParent = GetParent(hWnd);
            WndObj parentObj = WndMgr::fromHwnd(hParent);
            if (hParent && parentObj)
            {
                SendMessageA(hParent, WM_CONTEXTMENU, (WPARAM)hWnd, lp);
            }
        }
    }
    break;
    default:
        if (msg >= WM_KEYFIRST && msg <= WM_KEYLAST)
        {
            return 1; // not handed.
        }
    }
    return 0;
}

BOOL ShowWindow(HWND hWnd, int nCmdShow)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
    { // ipc call
        if (!IsWindow(hWnd))
            return FALSE;
    }
    return SendMessage(hWnd, UM_SHOWWINDOW, nCmdShow, 0);
}

BOOL MoveWindow(HWND hWnd, int x, int y, int nWidth, int nHeight, BOOL bRepaint)
{
    return SetWindowPos(hWnd, 0, x, y, nWidth, nHeight, SWP_NOZORDER | (bRepaint ? 0 : SWP_NOREDRAW));
}

BOOL IsWindowVisible(HWND hWnd)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->IsWindowVisible(hWnd);
}

BOOL IsZoomed(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return wndObj->state == WS_Maximized;
    }
    else
    {
        return SConnMgr::instance()->getConnection()->IsZoomed(hWnd);
    }
}

BOOL IsIconic(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return wndObj->state == WS_Minimized;
    }
    else
    {
        return SConnMgr::instance()->getConnection()->IsIconic(hWnd);
    }
}

int GetWindowTextW(HWND hWnd, LPWSTR lpszStringBuf, int nMaxCount)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnGetWindowTextW(hWnd, lpszStringBuf, nMaxCount);
}

int GetWindowTextA(HWND hWnd, LPSTR lpszStringBuf, int nMaxCount)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnGetWindowTextA(hWnd, lpszStringBuf, nMaxCount);
}

int GetWindowTextLengthW(HWND hWnd)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnGetWindowTextLengthW(hWnd);
}

int GetWindowTextLengthA(HWND hWnd)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnGetWindowTextLengthA(hWnd);
}

BOOL SetWindowTextW(HWND hWnd, LPCWSTR lpszString)
{
    std::string str;
    tostring(lpszString, -1, str);
    return SetWindowTextA(hWnd, str.c_str());
}

BOOL SetWindowTextA(HWND hWnd, LPCSTR lpszString)
{
    return SendMessageA(hWnd, WM_SETTEXT, 0, (LPARAM)lpszString);
}

HDC GetDC(HWND hWnd)
{
    return GetDCEx(hWnd, nullptr, 0);
}

HDC GetDCEx(HWND hWnd, HRGN hrgnClip, DWORD flags)
{
    if (!hWnd)
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->GetDC();
    }
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj || !wndObj->hdc)
        return 0;
    HDC hdc = wndObj->hdc;
    int nSave = SaveDC(hdc);
    if (nSave == 0)
    {
        RECT rcClient;
        GetClientRect(hWnd, &rcClient);
        if (wndObj->dwStyle & WS_BORDER)
        {
            OffsetRect(&rcClient, GetSystemMetrics(SM_CXEDGE), GetSystemMetrics(SM_CYEDGE));
        }
        if (flags & DCX_WINDOW)
        {
            SetViewportOrgEx(hdc, 0, 0, NULL);
            ExcludeClipRect(hdc, rcClient.left, rcClient.top, rcClient.right, rcClient.bottom);
        }
        else
        {
            IntersectClipRect(hdc, rcClient.left, rcClient.top, rcClient.right, rcClient.bottom);
            SetViewportOrgEx(hdc, rcClient.left, rcClient.top, NULL);
        }
    }

    if (hrgnClip)
    {
        if (flags & DCX_EXCLUDERGN)
            ExtSelectClipRgn(hdc, hrgnClip, RGN_DIFF);
        else if (flags & DCX_INTERSECTRGN)
            ExtSelectClipRgn(hdc, hrgnClip, RGN_AND);
    }

    ++hdc->nDeferCommit;
    return hdc;
}

HDC GetWindowDC(HWND hWnd)
{
    return GetDCEx(hWnd, 0, DCX_WINDOW);
}

int ReleaseDC(HWND hWnd, HDC hdc)
{
    return ReleaseDCInternal(hWnd, hdc, TRUE);
}

static int ReleaseDCInternal(HWND hWnd, HDC hdc, BOOL bCommit)
{
    if (!hWnd)
    {
        SConnection *conn = SConnMgr::instance()->getConnection();
        return conn->ReleaseDC(hdc);
    }
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    RestoreDC(hdc, -1);
    // Balance this GetDC/ReleaseDC pair.  This must happen even for nested
    // pairs: SaveDC/RestoreDC above only tracks the clipping/state stack, while
    // nDeferCommit tracks every outstanding GetDC.  Skipping the decrement for
    // nested pairs leaves the count permanently positive and no frame is ever
    // presented.  nDeferCommit is deliberately not part of DCState either, so
    // RestoreDC() cannot undo this decrement.
    if (--hdc->nDeferCommit > 0)
        return 1;
    // Still inside a nested GetDC/ReleaseDC state stack: only the outermost
    // pair owns the canvas commit.
    if (hdc->nSave > 0)
        return 1;
    RECT rc;
#if defined(__APPLE__)
    if (!hdc->cgCtxOwned)
        return 1;
#elif defined(__OHOS__)
    if (hdc->hasDirty)
    {
        rc = hdc->dirtyRect;
        hdc->hasDirty = FALSE;
        hdc->dirtyRect = { 0, 0, 0, 0 };
    }
    else
    {
        return 1;
    }
#else
    GetClipBox(hdc, &rc);
#endif
    // State-only release (WM_PAINT erase phase): the pair has been balanced
    // and the DC state restored, but nothing has been painted yet, so keep the
    // drawing on the offscreen canvas.  The matching paint frame's release
    // will be the one that presents.
    if (!bCommit)
        return 1;
    wndObj->mConnection->commitCanvas(hWnd, rc);
    return 1;
}

int MapWindowPoints(HWND hWndFrom, HWND hWndTo, LPPOINT lpPoint, UINT nCount)
{
    if (hWndFrom == hWndTo)
        return 0;
    RECT rcFrom = {}, rcTo = {};
    if (hWndFrom && !GetWindowRect(hWndFrom, &rcFrom))
        return 0;
    if (hWndTo && !GetWindowRect(hWndTo, &rcTo))
        return 0;
    int xDiff = rcTo.left - rcFrom.left;
    int yDiff = rcTo.top - rcFrom.top;

    for (UINT i = 0; i < nCount; i++)
    {
        lpPoint[i].x -= xDiff;
        lpPoint[i].y -= yDiff;
    }
    return MAKELONG(-xDiff, -yDiff);
}

UINT GetDpiForWindow(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
        return wndObj->mConnection->GetDpi(TRUE);
    return SConnMgr::instance()->getConnection()->GetDpi(TRUE);
}

BOOL SetLayeredWindowAttributes(HWND hWnd, COLORREF crKey __attribute__((unused)), BYTE byAlpha, DWORD dwFlags)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    if ((wndObj->dwExStyle & WS_EX_LAYERED) == 0)
        return FALSE;
    if (dwFlags & LWA_COLORKEY)
    {
        return FALSE;
    }
    if ((dwFlags & LWA_ALPHA) && byAlpha != wndObj->byAlpha)
    {
        wndObj->byAlpha = byAlpha;
#if defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM && !defined(SWINX_USE_WAYLAND)
        if (wndObj->flags & kMapped)
#endif // defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM
            wndObj->mConnection->SetWindowOpacity(hWnd, byAlpha);
    }

    return TRUE;
}

int SetWindowRgn(HWND hWnd, HRGN hRgn, BOOL bRedraw)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    /* app 的区域单独留一份：客户区裁剪（见 wndclip.h）要与它求交后再下发，否则两者
       会互相覆盖——后调用的那个会把先调用的抹掉。 */
    if (hRgn)
    {
        if (!wndObj->hAppRgn && !(wndObj->hAppRgn = CreateRectRgn(0, 0, 0, 0)))
            return 0;
        if (!CombineRgn(wndObj->hAppRgn, hRgn, hRgn, RGN_COPY))
            return 0;
    }
    else if (wndObj->hAppRgn)
    {
        DeleteObject(wndObj->hAppRgn);
        wndObj->hAppRgn = NULL;
    }
    if (!SbRefreshWindowClip(hWnd, TRUE))
        return 0;
    if (bRedraw)
        InvalidateRect(hWnd, nullptr, TRUE);
    return 1;
}

BOOL TrackMouseEvent(LPTRACKMOUSEEVENT lpEventTrack)
{
    WndObj wndObj = WndMgr::fromHwnd(lpEventTrack->hwndTrack);
    if (!wndObj)
        return FALSE;
    if (lpEventTrack->dwFlags & TME_QUERY)
    {
        lpEventTrack->dwFlags = wndObj->hoverInfo.dwFlags;
        lpEventTrack->dwHoverTime = wndObj->hoverInfo.dwHoverTime;
        return TRUE;
    }
    wndObj->hoverInfo.dwFlags = lpEventTrack->dwFlags;
    wndObj->hoverInfo.dwHoverTime = lpEventTrack->dwHoverTime;
    return TRUE;
}

HWND GetWindow(HWND hWnd, UINT uCmd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    else
        return wndObj->mConnection->GetWindow(hWnd, wndObj.data(), uCmd);
}

//-------------------------------------------------------------
// scrollbar api
BOOL EnableScrollBar(HWND hWnd, UINT wSBflags, UINT wArrows)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)

    {
        ScrollBar &sb = wndObj->sbHorz;
        sb.nState = wSBflags & SB_HORZ ? (BuiltinImage::St_Normal) : (BuiltinImage::St_Disable);
        sb.uArrowFlags = wArrows;
    }
    {
        ScrollBar &sb = wndObj->sbVert;
        sb.nState = wSBflags & SB_VERT ? (BuiltinImage::St_Normal) : (BuiltinImage::St_Disable);
        sb.uArrowFlags = wArrows;
    }
    InvalidateRect(hWnd, NULL, TRUE);
    return TRUE;
}

BOOL ShowScrollBar(HWND hWnd, int wBar, BOOL bShow)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    if (bShow)
    {
        if (wBar & SB_VERT)
        {
            wndObj->showSbFlags |= SB_VERT;
            wndObj->dwExStyle |= WS_VSCROLL;
        }
        if (wBar & SB_HORZ)
        {
            wndObj->showSbFlags |= SB_HORZ;
            wndObj->dwExStyle |= WS_HSCROLL;
        }
    }
    else
    {
        if (wBar & SB_VERT)
        {
            wndObj->showSbFlags &= ~SB_VERT;
            wndObj->dwExStyle &= ~WS_VSCROLL;
        }
        if (wBar & SB_HORZ)
        {
            wndObj->showSbFlags &= ~SB_HORZ;
            wndObj->dwExStyle &= ~WS_HSCROLL;
        }
    }
    /* 滚动条显示/隐藏会改变客户区的大小 */
    SbRefreshWindowClip(hWnd, FALSE);
    SbRefreshChildClips(hWnd);
    InvalidateRect(hWnd, NULL, TRUE);
    return TRUE;
}

static BOOL GetScrollInfoByMask(LPSCROLLINFO dst, const LPCSCROLLINFO src, UINT fMask)
{
    if (fMask & SIF_PAGE)
    {
        if (src->nPage <= 0)
            return FALSE;
        dst->nPage = src->nPage;
    }
    if (fMask & SIF_POS)
    {
        dst->nPos = src->nPos;
    }
    if (fMask & SIF_TRACKPOS)
    {
        dst->nTrackPos = src->nTrackPos;
    }
    if (fMask & SIF_RANGE)
    {
        if (src->nMax < src->nMin)
            return FALSE;
        dst->nMin = src->nMin;
        dst->nMax = src->nMax;
    }
    return TRUE;
}

static BOOL SetScrollInfoByMask(LPSCROLLINFO dst, const LPCSCROLLINFO src, UINT fMask)
{
    if (fMask & SIF_PAGE)
    {
        if (src->nPage <= 0)
            return FALSE;
        dst->nPage = src->nPage;
    }
    if (fMask & SIF_POS)
    {
        dst->nPos = src->nPos;
    }
    if (fMask & SIF_TRACKPOS)
    {
        dst->nTrackPos = src->nTrackPos;
    }
    if (fMask & SIF_RANGE)
    {
        if (src->nMax < src->nMin)
            return FALSE;
        dst->nMin = src->nMin;
        dst->nMax = src->nMax;
    }
    int posMax = dst->nMax - dst->nPage + 1;
    if (dst->nTrackPos != -1)
    {
        if (dst->nTrackPos < dst->nMin)
            dst->nTrackPos = dst->nMin;
        if (dst->nTrackPos > posMax)
        {
            dst->nTrackPos = posMax;
            if (dst->nTrackPos < dst->nMin)
                dst->nTrackPos = dst->nMin;
        }
    }
    if (dst->nPos < dst->nMin)
        dst->nPos = dst->nMin;
    if (dst->nPos > posMax)
    {
        dst->nPos = posMax;
        if (dst->nPos < dst->nMin)
            dst->nPos = dst->nMin;
    }
    return TRUE;
}

int SetScrollInfo(HWND hWnd, int fnBar, LPCSCROLLINFO lpsi, BOOL fRedraw)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    BOOL bRet = FALSE;
    BOOL bSwitch = FALSE;
    if (fnBar == SB_VERT)
    {
        SCROLLINFO &sb = wndObj->sbVert;
        bRet = SetScrollInfoByMask(&sb, lpsi, lpsi->fMask);
        if (bRet)
        {
            BOOL bEnable = (uint32_t)(sb.nMax - sb.nMin + 1) > sb.nPage;
            BOOL bPrev = wndObj->dwStyle & WS_VSCROLL ? TRUE : FALSE;
            if (bEnable != bPrev)
            {
                bSwitch = TRUE;
                if (bEnable)
                {
                    wndObj->dwStyle |= WS_VSCROLL;
                    wndObj->showSbFlags |= SB_VERT;
                }
                else
                {
                    wndObj->dwStyle &= ~WS_VSCROLL;
                    wndObj->showSbFlags &= ~SB_VERT;
                }
            }
        }
    }
    else if (fnBar == SB_HORZ)
    {
        SCROLLINFO &sb = wndObj->sbHorz;
        bRet = SetScrollInfoByMask(&sb, lpsi, lpsi->fMask);
        if (bRet)
        {
            BOOL bEnable = (uint32_t)(sb.nMax - sb.nMin + 1) > sb.nPage;
            BOOL bPrev = wndObj->dwStyle & WS_HSCROLL ? TRUE : FALSE;
            if (bEnable != bPrev)
            {
                bSwitch = TRUE;
                if (bEnable)
                {
                    wndObj->dwStyle |= WS_HSCROLL;
                    wndObj->showSbFlags |= SB_HORZ;
                }
                else
                {
                    wndObj->dwStyle &= ~WS_HSCROLL;
                    wndObj->showSbFlags &= ~SB_HORZ;
                }
            }
        }
    }
    else
    {
        return FALSE;
    }
    if (bRet && bSwitch)
    {
        /* 滚动条出现/消失会改变客户区的大小 */
        SbRefreshWindowClip(hWnd, FALSE);
        SbRefreshChildClips(hWnd);
    }
    if (bRet && fRedraw)
    {
        if (bSwitch)
        {
            RECT rcWnd = wndObj->rc;
            OffsetRect(&rcWnd, -rcWnd.left, -rcWnd.top);
            InvalidateRect(hWnd, &rcWnd, TRUE);
        }
        else
        {
            RECT rcBar;
            if (GetScrollBarRect(hWnd, fnBar, &rcBar))
                InvalidateRect(hWnd, &rcBar, TRUE);
        }
    }
    return TRUE;
}

BOOL GetScrollInfo(HWND hWnd, int fnBar, LPSCROLLINFO lpsi)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    if (fnBar == SB_VERT)
    {
        GetScrollInfoByMask(lpsi, &wndObj->sbVert, lpsi->fMask);
    }
    else if (fnBar == SB_HORZ)
    {
        GetScrollInfoByMask(lpsi, &wndObj->sbHorz, lpsi->fMask);
    }
    else
    {
        return FALSE;
    }
    return TRUE;
}

int GetScrollPos(HWND hWnd, int nBar)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    if (nBar != SB_VERT && nBar != SB_HORZ)
        return 0;
    SCROLLINFO &si = nBar == SB_VERT ? wndObj->sbVert : wndObj->sbHorz;
    return si.nPos;
}

int SetScrollPos(HWND hWnd, int nBar, int nPos, BOOL bRedraw)
{
    SCROLLINFO si;
    si.fMask = SIF_POS;
    si.nPos = nPos;
    return SetScrollInfo(hWnd, nBar, &si, bRedraw);
}

BOOL GetScrollRange(HWND hWnd, int nBar, LPINT lpMinPos, LPINT lpMaxPos)
{
    SCROLLINFO si;
    si.fMask = SIF_RANGE;
    if (!GetScrollInfo(hWnd, nBar, &si))
        return FALSE;
    if (lpMinPos)
        *lpMinPos = si.nMin;
    if (lpMaxPos)
        *lpMaxPos = si.nMax;
    return TRUE;
}

BOOL SetScrollRange(HWND hWnd, int nBar, int nMinPos, int nMaxPos, BOOL bRedraw)
{
    SCROLLINFO si;
    si.fMask = SIF_RANGE;
    si.nMax = nMaxPos;
    si.nMin = nMinPos;
    return SetScrollInfo(hWnd, nBar, &si, bRedraw);
}

/* 窗口矩形换算：由期望的客户区矩形反推窗口矩形（Win32 的 AdjustWindowRect* 族语义）。
 *
 * swinx 的窗口矩形与客户区之间只差 swinx 自己画的那圈边框，其余非客户区都不占窗口矩形：
 *
 *   - 边框：唯一由 swinx 绘制的非客户区，且只有 WS_BORDER 一种。厚度是四周各一圈
 *     SM_CXEDGE / SM_CYEDGE——依据是本文件 GetClientRect、GetDCEx、GetScrollBarRect、
 *     OnNcPaint 四处都按"客户区 = 窗口矩形四周各内缩一圈"换算（即 InflateRect(-edge, -edge)），
 *     因此反推就是四周各外扩一圈。
 *   - 标题栏 / 调整边框：带 WS_CAPTION 的窗口在创建时就已被清掉 WS_BORDER 位（见
 *     WIN_CreateWindowEx），边框改由原生窗口管理器画在窗口矩形之外——Linux 走
 *     _MOTIF_WM_HINTS 的 MWM_DECOR_*（platform/linux/SConnection.cpp 的 setMotifWindowFlags），
 *     macOS 走 NSWindowStyleMask（platform/cocoa/SNsWindow.mm 的 createNsHostWindow）；
 *     连 GetWindowRect 也只回 content 矩形（cocoa 侧显式做 contentRectForFrameRect），
 *     不含标题栏。故它们对窗口矩形的贡献是 0。
 *   - 菜单栏：swinx 不自绘（菜单栏由 SOUI 自己的菜单控件绘制），故 bMenu 不增加高度。
 *   - WS_EX_CLIENTEDGE / WS_EX_STATICEDGE / WS_EX_DLGMODALFRAME 的"客户区凹陷边框"未实现。
 *
 * 于是当前真正改变结果的只有 WS_BORDER 一项；标题栏与菜单栏两项仍按 Win32 的算式形状保留，
 * 将来 swinx 开始绘制这些非客户区时，只需让 GetSystemMetrics 返回真实尺寸即可。
 */
BOOL WINAPI AdjustWindowRectEx(LPRECT rect, DWORD style, BOOL menu, DWORD exStyle)
{
    if (!rect)
        return FALSE; // Win32 未定义该情形（实机会崩），此处按失败返回，不给出未换算的矩形

    // 是否带标题栏必须用原始 style 判定：WS_CAPTION 的定义含 WS_BORDER 位
    // （winuser.h: WS_BORDER|WS_DLGFRAME），下面这步归一化会把它清掉
    const BOOL bCaption = (style & WS_CAPTION) == WS_CAPTION;

    // 与 WIN_CreateWindowEx 保持一致：标题栏窗口的边框由原生 WM 负责，swinx 不画
    if (bCaption)
        style &= ~WS_BORDER;

    int cx = (style & WS_BORDER) ? GetSystemMetrics(SM_CXEDGE) : 0;
    int cy = (style & WS_BORDER) ? GetSystemMetrics(SM_CYEDGE) : 0;

    // 标题栏、菜单栏只占顶部，左右与底部不外扩
    int cyTop = 0;
    if (bCaption)
        cyTop += (exStyle & WS_EX_TOOLWINDOW) ? GetSystemMetrics(SM_CYSMSIZE) : GetSystemMetrics(SM_CYCAPTION);
    if (menu)
        cyTop += GetSystemMetrics(SM_CYMENU);

    rect->left -= cx;
    rect->top -= cy + cyTop;
    rect->right += cx;
    rect->bottom += cy;
    return TRUE;
}

int WINAPI GetDlgCtrlID(HWND hWnd)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return 0;
    if (!(wndObj->dwStyle & WS_CHILD))
        return 0;
    return wndObj->wIDmenu;
}

static HANDLE _getPropImpl(_Window *wnd, LPCSTR key)
{
    if (IS_INTRESOURCE(key))
    {
        std::map<UINT, void *>::iterator it = wnd->atomProps.find((UINT)(UINT_PTR)key);
        return it == wnd->atomProps.end() ? nullptr : it->second;
    }
    auto it = wnd->props.find(key);
    return it == wnd->props.end() ? nullptr : it->second;
}

static BOOL _setPropImpl(_Window *wnd, LPCSTR key, HANDLE hData)
{
    if (IS_INTRESOURCE(key))
    {
        UINT atom = (UINT)(UINT_PTR)key;
        if (hData)
            wnd->atomProps[atom] = hData;
        else
            wnd->atomProps.erase(atom);
        return TRUE;
    }
    if (hData)
        wnd->props[key] = hData;
    else
        wnd->props.erase(key);
    return TRUE;
}

static HANDLE _removePropImpl(_Window *wnd, LPCSTR lpString)
{
    HANDLE ret = _getPropImpl(wnd, lpString);
    if (IS_INTRESOURCE(lpString))
        wnd->atomProps.erase((UINT)(UINT_PTR)lpString);
    else
        wnd->props.erase(lpString);
    return ret;
}

void *GetPropW(HWND hWnd, LPCWSTR lpString)
{
    if (!lpString)
        return nullptr;
    if (IS_INTRESOURCE(lpString))
    {
        return GetPropA(hWnd, (LPCSTR)lpString);
    }
    else
    {
        std::string str;
        tostring(lpString, -1, str);
        return GetPropA(hWnd, str.c_str());
    }
}

void *GetPropA(HWND hWnd, LPCSTR lpString)
{
    if (!lpString)
        return nullptr;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return nullptr;
    return _getPropImpl(wndObj.data(), lpString);
}

BOOL SetPropW(HWND hWnd, LPCWSTR lpString, HANDLE hData)
{
    if (!lpString)
        return FALSE;
    if (IS_INTRESOURCE(lpString))
    {
        return SetPropA(hWnd, (LPCSTR)lpString, hData);
    }
    else
    {
        std::string str;
        tostring(lpString, -1, str);
        return SetPropA(hWnd, str.c_str(), hData);
    }
}

BOOL SetPropA(HWND hWnd, LPCSTR lpString, HANDLE hData)
{
    if (!lpString)
        return FALSE;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    return _setPropImpl(wndObj.data(), lpString, hData);
}

HANDLE RemovePropW(HWND hWnd, LPCWSTR lpString)
{
    if (!lpString)
        return nullptr;
    if (IS_INTRESOURCE(lpString))
    {
        return RemovePropA(hWnd, (LPCSTR)lpString);
    }
    else
    {
        std::string str;
        tostring(lpString, -1, str);
        return RemovePropA(hWnd, str.c_str());
    }
}

HANDLE RemovePropA(HWND hWnd, LPCSTR lpString)
{
    if (!lpString)
        return nullptr;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return nullptr;
    return _removePropImpl(wndObj.data(), lpString);
}

LONG WINAPI GetMessageTime(VOID)
{
    return SConnMgr::instance()->getConnection()->GetMsgTime();
}

DWORD WINAPI GetMessagePos(VOID)
{
    return SConnMgr::instance()->getConnection()->GetMsgPos();
}

BOOL WINAPI IsChild(HWND hWndParent, HWND hWnd)
{
    HWND parent = GetParent(hWnd);
    while (parent)
    {
        if (parent == hWndParent)
            return TRUE;
        parent = GetParent(parent);
    }
    return FALSE;
}

BOOL TranslateMessage(const LPMSG pMsg)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    if (!conn)
        return FALSE;
    return conn->TranslateMessage(pMsg);
}

BOOL DispatchMessage(const LPMSG pMsg)
{
    if (!pMsg->hwnd)
        return FALSE;
    if (pMsg->message == WM_PAINT && !IsWindowVisible(pMsg->hwnd))
    {
        return FALSE;
    }
    if (pMsg->message == UM_CALLHOOK)
    { // call hook proc for inter thread
        SConnection *conn = SConnMgr::instance()->getConnection();
        if (!conn)
            return FALSE;
        CallHookData *data = (CallHookData *)pMsg->lParam;
        conn->BeforeProcMsg(pMsg->hwnd, pMsg->message, pMsg->wParam, pMsg->lParam);
        LRESULT ret = data->proc(data->code, data->wp, data->lp);
        conn->AfterProcMsg(pMsg->hwnd, pMsg->message, pMsg->wParam, pMsg->lParam, ret);
        return TRUE;
    }
    WNDPROC wndProc = (WNDPROC)GetWindowLongPtrA(pMsg->hwnd, GWLP_WNDPROC);
    if (!wndProc)
        return FALSE;
    CallWindowProcPriv(wndProc, pMsg->hwnd, pMsg->message, pMsg->wParam, pMsg->lParam);
    return TRUE;
}

HWND WINAPI GetDlgItem(_In_opt_ HWND hDlg, _In_ int nIDDlgItem)
{
    HWND hChild = GetWindow(hDlg, GW_CHILD);
    while (hChild)
    {
        WndObj wndObj = WndMgr::fromHwnd(hChild);
        if (wndObj && (int)wndObj->wIDmenu == nIDDlgItem)
            return hChild;
        hChild = GetWindow(hChild, GW_HWNDNEXT);
    }
    return 0;
}

int WINAPI ScrollWindowEx(HWND hWnd __attribute__((unused)), int dx __attribute__((unused)), int dy __attribute__((unused)), const RECT *prcScroll __attribute__((unused)), const RECT *prcClip __attribute__((unused)), HRGN hrgnUpdate __attribute__((unused)), LPRECT prcUpdate __attribute__((unused)), UINT flags __attribute__((unused)))
{
    // todo:hjx
    return 0;
}

UINT WINAPI RegisterWindowMessageA(_In_ LPCSTR lpString)
{
    SConnection *conn = SConnMgr::instance()->getConnection();
    return conn->RegisterMessage(lpString);
}

UINT WINAPI RegisterWindowMessageW(_In_ LPCWSTR lpString)
{
    std::string str;
    tostring(lpString, -1, str);
    return RegisterWindowMessageA(str.c_str());
}

BOOL WINAPI IsWindowUnicode(HWND hWnd __attribute__((unused))) // 故意返回 FALSE，语义见下方 return 处说明
{
    return FALSE; // 故意返回 FALSE：swinx 内部统一以 UTF-8 存储窗口文本；Windows 同时提供 wchar(Unicode) 与多字节(ANSI) 两套 API，UTF-8 在此对应"多字节"代码路径（GetACP() 返回 CP_UTF8）。返回 FALSE 正确映射到多字节路径，与 Windows 双轨语义一致，并非缺陷。
}

BOOL WINAPI EnumWindows(WNDENUMPROC lpEnumFunc, LPARAM lParam)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnEnumWindows(0, 0, lpEnumFunc, lParam);
}

BOOL WINAPI EnumChildWindows(HWND hWndParent, WNDENUMPROC lpEnumFunc, LPARAM lParam)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnEnumWindows(hWndParent, 0, lpEnumFunc, lParam);
}

BOOL WINAPI FlashWindowEx(PFLASHWINFO pfwi)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->FlashWindowEx(pfwi);
}

BOOL WINAPI FlashWindow(HWND hWnd, BOOL bInvert __attribute__((unused)))
{
    FLASHWINFO info = {};
    info.cbSize = sizeof(info);
    info.hwnd = hWnd;
    info.dwFlags = FLASHW_ALL | FLASHW_TIMER;
    info.dwTimeout = 200;
    info.uCount = 5;
    return FlashWindowEx(&info);
}

/***********************************************************************
 *           AnimateWindow (USER32.@)
 */
BOOL WINAPI AnimateWindow(HWND hwnd, DWORD time __attribute__((unused)), DWORD flags)
{
    if (!IsWindow(hwnd) || (!(flags & AW_HIDE)) == IsWindowVisible(hwnd))
    {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
    }
    // todo: hjx
    ShowWindow(hwnd, (flags & AW_HIDE) ? SW_HIDE : ((flags & AW_ACTIVATE) ? SW_SHOW : SW_SHOWNA));
    return TRUE;
}

HWND WINAPI FindWindowA(LPCSTR lpClassName, LPCSTR lpWindowName)
{
    return FindWindowExA(0, 0, lpClassName, lpWindowName);
}

HWND WINAPI FindWindowW(LPCWSTR lpClassName, LPCWSTR lpWindowName)
{
    return FindWindowExW(0, 0, lpClassName, lpWindowName);
}

HWND WINAPI FindWindowExA(HWND hParent, HWND hChildAfter, LPCSTR lpClassName, LPCSTR lpWindowName)
{
    SConnection *pConn = SConnMgr::instance()->getConnection();
    return pConn->OnFindWindowEx(hParent, hChildAfter, lpClassName, lpWindowName);
}

HWND WINAPI FindWindowExW(HWND hParent, HWND hChildAfter, LPCWSTR lpClassName, LPCWSTR lpWindowName)
{
    std::string strCls, strWnd;
    tostring(lpWindowName, -1, strWnd);
    if (IS_INTRESOURCE(lpClassName))
    {
        return FindWindowExA(hParent, hChildAfter, (LPCSTR)lpClassName, lpWindowName ? strWnd.c_str() : nullptr);
    }
    else
    {
        tostring(lpClassName, -1, strCls);
        return FindWindowExA(hParent, hChildAfter, strCls.c_str(), lpWindowName ? strWnd.c_str() : nullptr);
    }
}

HMENU WINAPI GetSystemMenu(HWND hWnd, BOOL bRevert)
{
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        HMENU hRet = wndObj->hSysMenu;
        if (bRevert)
        {
            int nItems = GetMenuItemCount(hRet);
            for (int i = nItems - 1; i >= 0; i--)
            {
                DeleteMenu(hRet, i, MF_BYPOSITION);
            }
            return 0;
        }
        return hRet;
    }
    return 0;
}

BOOL GetWindowPlacement(HWND hWnd, WINDOWPLACEMENT *lpwndpl)
{
    if (!lpwndpl || lpwndpl->length < sizeof(WINDOWPLACEMENT))
        return FALSE;

    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;

    lpwndpl->flags = 0;
    lpwndpl->ptMinPosition.x = -1;
    lpwndpl->ptMinPosition.y = -1;
    lpwndpl->rcNormalPosition = wndObj->rc;

    switch (wndObj->state)
    {
    case WS_Minimized:
        lpwndpl->showCmd = SW_SHOWMINIMIZED;
        lpwndpl->ptMaxPosition.x = -1;
        lpwndpl->ptMaxPosition.y = -1;
        break;
    case WS_Maximized:
        lpwndpl->showCmd = SW_SHOWMAXIMIZED;
        lpwndpl->ptMaxPosition.x = 0;
        lpwndpl->ptMaxPosition.y = 0;
        break;
    case WS_Normal:
    default:
        lpwndpl->showCmd = SW_SHOWNORMAL;
        lpwndpl->ptMaxPosition.x = -1;
        lpwndpl->ptMaxPosition.y = -1;
        break;
    }

    return TRUE;
}

BOOL SetWindowPlacement(HWND hWnd, WINDOWPLACEMENT *lpwndpl)
{
    if (!lpwndpl || lpwndpl->length < sizeof(WINDOWPLACEMENT))
        return FALSE;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (!wndObj)
        return FALSE;
    BOOL bRet = SetWindowPos(hWnd, 0, lpwndpl->rcNormalPosition.left, lpwndpl->rcNormalPosition.top, lpwndpl->rcNormalPosition.right - lpwndpl->rcNormalPosition.left, lpwndpl->rcNormalPosition.bottom - lpwndpl->rcNormalPosition.top, SWP_NOZORDER | SWP_NOACTIVATE);
    if (!bRet)
        return FALSE;
    return ShowWindow(hWnd, lpwndpl->showCmd);
}

#ifdef ENABLE_VIRTUAL_HWND
BOOL WINAPI RegisterVirtualHWND(UINT_PTR externalId, HWND hParent, DWORD dwStyle, DWORD dwExStyle, const RECT *prc, int ctrlId)
{
    return SConnection::RegisterVirtualHWND(externalId, hParent, dwStyle, dwExStyle, prc, ctrlId);
}
BOOL WINAPI UnregisterVirtualHWND(UINT_PTR externalId)
{
    return SConnection::UnregisterVirtualHWND(externalId);
}
#endif // ENABLE_VIRTUAL_HWND
