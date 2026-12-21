/*
 * SConnection.h -- FreeRTOS platform connection.
 *
 * Modeled on src/platform/mobile/SConnection.h (the framework's non-xcb
 * platform shape): the connection owns a Win32-style message queue, timers,
 * keyboard state and caret, and exposes the Win32 window-management surface
 * the swinx core (wnd.cpp / nativewnd.cpp / uimsg.cpp ...) expects.  All
 * blocking / waiting primitives are built on the FreeRTOS-backed Win32
 * compat layer in this directory (winobjs.cpp, declared via sysapi.h) plus
 * the STL shims (platform/freertos/stl).
 *
 * FreeRTOS specifics vs mobile:
 *   - no g_platformAPI injection point: the queue is driven directly by
 *     postMsg() from input drivers / app code;
 *   - timers are managed inside the connection (tick based) instead of the
 *     OS timer service;
 *   - rendering is software: windows paint into cairo image surfaces and
 *     commitCanvas() blits dirty regions into framebuffer.h's framebuffer.
 */
#ifndef _SWINX_FREERTOS_SCONNECTION_H_
#define _SWINX_FREERTOS_SCONNECTION_H_

#include <windows.h>
#include <hkl.h> // HKL 取值编码约定（swinx 内部头）
#include <map>
#include <set>
#include <list>
#include <mutex>
#include <atomic>
#include <vector>
#include <memory>
#include <SRwLock.hpp>
#include <sdc.h>
#include <uimsg.h>
#include "SConnBase.h"
#include "SClipboard.h"
#include "countmutex.h"

struct TimerInfo
{
    UINT_PTR id;
    HWND hWnd;
    UINT elapse;
    UINT fireRemain;
    TIMERPROC proc;
};

class _Window;

class SConnection {
public:
    enum {
        TM_CARET = -100,
        TS_CARET = 500,
        TM_FLASH = -101,
        TM_HOVERDELAY = -50,
    };

    SConnection(int screenNum);
    ~SConnection();

    void BeforeProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp);
    void AfterProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT res);

    SHORT GetKeyState(int vk);
    BOOL GetKeyboardState(PBYTE lpKeyState);
    SHORT GetAsyncKeyState(int vk);
    UINT MapVirtualKey(UINT uCode, UINT uMapType) const;

    // input injection support (see input.h): driver/test level state setters
    // that keep GetKeyState / GetCursorPos consistent with injected events
    void SetKeyDown(UINT vk, bool down);
    void ToggleKeyState(UINT vk);
    void SetCursorPos(int x, int y);

    // Focus-driven soft keyboard: forwards to the platform handler
    // registered through input.h (no g_platformAPI on this port).
    BOOL ShowSoftKeyboard(HWND hWnd, BOOL bShow);

    UINT GetDoubleClickTime() const;
    LONG GetMsgTime() const;
    DWORD GetMsgPos() const;
    DWORD GetQueueStatus(UINT flags);
    bool waitMsg(UINT timeOut = INFINITE);
    int waitMutliObjectAndMsg(const HANDLE *handles, int nCount, DWORD timeout, BOOL fWaitAll, DWORD dwWaitMask);

    BOOL TranslateMessage(const MSG *pMsg);
    BOOL peekMsg(LPMSG pMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg);
    BOOL getMsg(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax);
    void postMsg(HWND hWnd, UINT message, WPARAM wp, LPARAM lp);
    void postMsg2(BOOL bWideChar, HWND hWnd, UINT message, WPARAM wp, LPARAM lp, MsgReply *reply);
    void postCallbackTask(CbTask *pTask);

    UINT_PTR SetTimer(HWND hWnd, UINT_PTR id, UINT uElapse, TIMERPROC proc);
    BOOL KillTimer(HWND hWnd, UINT_PTR id);
    HDC GetDC();
    BOOL ReleaseDC(HDC hdc);

    HWND SetCapture(HWND hCapture);
    BOOL ReleaseCapture();
    HWND GetCapture() const;
    HCURSOR SetCursor(HWND hWnd, HCURSOR cursor);
    HCURSOR GetCursor();
    BOOL DestroyCursor(HCURSOR cursor);
    void SetTimerBlock(bool bBlock);

    HWND GetActiveWnd() const;
    BOOL SetActiveWindow(HWND hWnd);
    HWND WindowFromPoint(POINT pt, HWND hWnd) const;
    BOOL IsWindow(HWND hWnd) const;
    void SetWindowPos(HWND hWnd, int x, int y) const;
    void SetWindowSize(HWND hWnd, int cx, int cy) const;

    // 窗口几何策略：默认位置按缓存短路、尺寸原样下发（见 wnd.cpp WM_WINDOWPOSCHANGED）。
    bool NeedApplyWindowPos(HWND, int x, int y, const RECT &rc) const
    { return x != rc.left || y != rc.top; }
    // 尺寸未变则不下发到原生窗口（缓存可信），等价于原 wnd.cpp 的公共短路。
    bool NeedApplyWindowSize(HWND, int &cx, int &cy, const RECT &rc) const
    { return cx != rc.right - rc.left || cy != rc.bottom - rc.top; }
    BOOL MoveWindow(HWND hWnd, int x, int y, int cx, int cy) const;
    BOOL GetCursorPos(LPPOINT ppt) const;
    int GetDpi(BOOL bx) const;
    void KillWindowTimer(HWND hWnd);

    HWND GetForegroundWindow();
    BOOL SetForegroundWindow(HWND hWnd);
    BOOL BringWindowToTop(HWND hWnd);
    BOOL SetWindowOpacity(HWND hWnd, BYTE byAlpha);
    BOOL SetWindowRgn(HWND hWnd, HRGN hRgn);
    HKL ActivateKeyboardLayout(HKL hKl);
    // 键盘布局（HKL）抽象：FreeRTOS 无系统输入法，仅做存储/循环
    HKL GetKeyboardLayout(DWORD idThread);
    UINT GetKeyboardLayoutList(int nBuff, HKL *lpList);
    HBITMAP GetDesktopBitmap();

    HWND GetFocus() const;
    BOOL SetFocus(HWND hWnd);
    BOOL IsDropTarget(HWND hWnd);
    BOOL FlashWindowEx(PFLASHWINFO info);
    int OnGetClassName(HWND hWnd, LPSTR lpClassName, int nMaxCount);
    BOOL OnSetWindowText(HWND hWnd, _Window *wndObj, LPCSTR lpszString);
    int OnGetWindowTextLengthA(HWND hWnd);
    int OnGetWindowTextLengthW(HWND hWnd);
    int OnGetWindowTextA(HWND hWnd, char *buf, int bufLen);
    int OnGetWindowTextW(HWND hWnd, wchar_t *buf, int bufLen);
    HWND OnFindWindowEx(HWND hParent, HWND hChildAfter, LPCSTR lpClassName, LPCSTR lpWindowName);
    BOOL OnEnumWindows(HWND hParent, HWND hChildAfter, WNDENUMPROC lpEnumFunc, LPARAM lParam);
    HWND OnGetAncestor(HWND hwnd, UINT gaFlags);
    HMONITOR MonitorFromWindow(HWND hWnd, DWORD dwFlags);
    HMONITOR MonitorFromPoint(POINT pt, DWORD dwFlags);
    HMONITOR MonitorFromRect(LPCRECT lprc, DWORD dwFlags);
    // 多显示器接口（FreeRTOS 单屏退化实现）
    int GetMonitorCount() const;
    HMONITOR GetMonitor(int index) const;
    HMONITOR GetPrimaryMonitor() const;
    bool GetMonitorRect(HMONITOR hMonitor, RECT *prc) const;
    bool GetMonitorWorkRect(HMONITOR hMonitor, RECT *prc) const;
    bool IsPrimaryMonitor(HMONITOR hMonitor) const;

    int GetScreenWidth(HMONITOR hMonitor) const;
    int GetScreenHeight(HMONITOR hMonitor) const;
    HWND GetScreenWindow() const;
    void UpdateWindowIcon(HWND hWnd, _Window *wndObj);
    uint32_t GetVisualID(BOOL bScreen) const;
    uint32_t GetCmap() const;
    void SetZOrder(HWND hWnd, _Window *wndObj, HWND hWndInsertAfter);
    void OnStyleChanged(HWND hWnd, _Window *wndObj, DWORD oldStyle, DWORD newStyle);
    void OnExStyleChanged(HWND hWnd, _Window *wndObj, DWORD oldStyle, DWORD newStyle);
    void SendClientMessage(HWND hWnd, uint32_t type, uint32_t *data, int len);
    uint32_t GetIpcAtom() const;
    cairo_surface_t *CreateWindowSurface(HWND hWnd, int cx, int cy);
    cairo_surface_t *ResizeSurface(cairo_surface_t *surface, HWND hWnd, int cx, int cy);
    DWORD GetWndProcessId(HWND hWnd);
    HWND WindowFromPoint(POINT pt);
    BOOL GetClientRect(HWND hWnd, RECT *pRc);
    void SendSysCommand(HWND hWnd, int nCmd);
    BOOL IsWindowVisible(HWND hWnd) const;
    HWND GetWindow(HWND hWnd, _Window *wndObj, UINT uCmd);
    UINT RegisterMessage(LPCSTR lpString);
    UINT RegisterClipboardFormatA(LPCSTR pszName);
    BOOL NotifyIcon(DWORD dwMessage, PNOTIFYICONDATAA lpData);
    HMONITOR GetScreen(DWORD dwFlags) const;
    void updateWindow(HWND hWnd, const RECT &rc);
    void commitCanvas(HWND hWnd, const RECT &rc);
    // ---- framebuffer 合成（无合成器，多个窗口共用同一块 framebuffer）----
    // 把 hWnd 画布的一块（窗口局部坐标）blit 到 framebuffer；返回真的有像素上屏
    bool blitCanvas(HWND hWnd, const RECT &rcLocal) const;
    // 按 z 序自底向顶重排一块屏幕区域（rcScreen 为屏幕坐标）：对每个与该区域
    // 相交的窗口，blit 它画布中对应的那一块。用于"上层窗口消失/挪走"之后曝露
    // 出来的区域——那些窗口没有收到 WM_PAINT 的机会，但它们的画布还保留着最近
    // 一帧，重新 blit 就能恢复遮挡关系。
    // 只重排需要的这块，是因为每次 blit 都要走一次 SPI 上屏：320x240 全屏约
    // 21ms，屏幕上能看出自上而下扫一遍（关弹窗时"闪一下"）；一个 292x64 的
    // 弹窗区域约 6ms，且不跨越整个屏幕，肉眼无感。
    // hSkip：跳过某个窗口（它正要离开自己的旧矩形，别把旧内容又贴回去）。
    void composeRegion(const RECT &rcScreen, HWND hSkip = NULL) const;
    // 整屏重排：z 序真的被打乱时（SetZOrder）才需要。
    void composeScreen(HWND hSkip = NULL) const;
    // 把 rcScreen 交给最上面那个与它相交的下层窗口去重绘（异步，合并进它下一次
    // WM_PAINT）。用于"上层窗口消失"：既不能贴旧画布（会先闪旧画面、再被新画面
    // 盖掉，看起来就是关弹窗闪两下），也不能什么都不做（残影会留到下一帧）。
    void invalidateBelow(const RECT &rcScreen) const;
    // 把 z 序在 hWnd 之上、与 rcScreen（屏幕坐标）相交的窗口重新 blit 回去，
    // 保住遮挡：下层窗口的重绘不能烧穿上层弹出窗。
    void composeAbove(HWND hWnd, const RECT &rcScreen) const;
    void EnableWindow(HWND hWnd, BOOL bEnable);
    BOOL IsIconic(HWND hWnd) const;
    BOOL IsZoomed(HWND hWnd) const;
    int ShowCursor(BOOL bShow);

    UINT GetRawInputDeviceList(
            _Out_writes_opt_(*puiNumDevices) PRAWINPUTDEVICELIST pRawInputDeviceList,
            _Inout_ PUINT puiNumDevices,
            _In_ UINT cbSize);
    UINT GetRawInputDeviceInfoA(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize);
    UINT GetRawInputDeviceInfoW(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize);

    struct CaretInfo
    {
        HWND hOwner;
        HBITMAP hBmp;
        int nWidth;
        int nHeight;
        int x;
        int y;
        int nVisible;
    };

    BOOL CreateCaret(HWND hWnd, HBITMAP hBitmap, int nWidth, int nHeight);
    BOOL DestroyCaret();
    BOOL ShowCaret(HWND hWnd);
    BOOL HideCaret(HWND hWnd);
    BOOL SetCaretPos(int X, int Y);
    BOOL GetCaretPos(LPPOINT lpPoint);
    const CaretInfo *GetCaretInfo() const;
    void SetCaretBlinkTime(UINT blinkTime);
    UINT GetCaretBlinkTime() const;
    void GetWorkArea(HMONITOR hMonitor, RECT *prc) const;

    SClipboard *getClipboard();
    BOOL EmptyClipboard();
    BOOL IsClipboardFormatAvailable(UINT format);
    BOOL OpenClipboard(HWND hWndNewOwner);
    BOOL CloseClipboard();
    HWND GetClipboardOwner();
    HANDLE GetClipboardData(UINT uFormat);
    HANDLE SetClipboardData(UINT uFormat, HANDLE hMem);

    void EnableDragDrop(HWND hWnd, BOOL enable);
    HRESULT DoDragDrop(IDataObject *pDataObject, IDropSource *pDropSource, DWORD dwOKEffect, DWORD *pdwEffect);
    HWND OnWindowCreate(_Window *wnd, CREATESTRUCT *cs, int depth);
    void OnWindowDestroy(HWND hWnd, _Window *wnd);
    void SetWindowVisible(HWND hWnd, _Window *wnd, BOOL bVisible, int nCmdShow);
    void SetParent(HWND hWnd, _Window *wnd, HWND parent);
    void SendExposeEvent(HWND hWnd, LPCRECT rc, BOOL bForce = FALSE);
    void SetWindowMsgTransparent(HWND hWnd, _Window *wndObj, BOOL bTransparent);
    void AssociateHIMC(HWND hWnd, _Window *wndObj, HIMC hIMC);

    void flush();
    void sync();
    BOOL IsScreenComposited() const;

protected:
    _Window *CreateVirtualWindowObject();
    void updateMsgQueue(DWORD dwTimeout);
    void postMsg(Msg *pMsg);

private:
    CountMutex m_mutex;
    HANDLE m_hQueueEvt;   // auto-reset event: wakes waitMsg() on new message
    std::list<Msg *> m_msgQueue;
    Msg *m_msgPeek;
    bool m_bMsgNeedFree;
    std::list<Msg *> m_msgStack;
    std::list<CbTask *> m_lstCallbackTask;
    std::list<TimerInfo> m_lstTimer;
    bool m_bBlockTimer;
    UINT_PTR m_nextTimerId;
    uint64_t m_tsLastMsg;
    std::atomic<bool> m_bQuit;
    tid_t m_tid;

    HDC m_deskDC;
    HBITMAP m_deskBmp;
    int m_screenNum;
    HWND m_hWndCapture;
    HWND m_hFocus;
    HWND m_hActive;
    HWND m_hForeground;
    HKL  m_hkl = 0;
    std::map<HWND, HCURSOR> m_wndCursor;
    std::map<std::string, UINT> m_regMessages;
    UINT m_nextRegMsg;
    BYTE m_keyboardState[256];
    int m_cursorCount;
    int m_screenW, m_screenH;
    int m_curX = 0, m_curY = 0;   // virtual cursor (input injection)
    CaretInfo m_caretInfo;
    UINT m_caretBlinkTime;
    SClipboard *m_clipboard;
    // z 序 = 创建序（底→顶）。这个端口没有窗口管理器，弹出窗（SDropDownWnd 等）
    // 是后建的普通 _Window，只有创建顺序能表达"谁盖着谁"。
    std::vector<HWND> m_zTop;
    // 至少成功上过一次屏的窗口：没画过的窗口画布是全 0（新建/刚 resize 过），
    // 参与合成前必须跳过，否则会在屏幕上刷出一块黑的。
    std::set<HWND> m_committed;
};

class SConnMgr {
    friend class SConnection;

public:
    static SConnMgr *instance();
    SConnection *getConnection(tid_t tid = 0, int screenNum = 0);
    HANDLE getProcessHeap();

private:
    SConnMgr();
    ~SConnMgr();

    HANDLE m_hHeap;
    std::recursive_mutex m_mutex;
    std::map<tid_t, SConnection *> m_conns;
};

#endif // _SWINX_FREERTOS_SCONNECTION_H_
