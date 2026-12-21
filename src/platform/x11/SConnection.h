#ifndef _SCONN_H_
#define _SCONN_H_

#include <windows.h>
#include <hkl.h> // HKL 取值编码约定（swinx 内部头）
#include <map>
#include <list>
#include <pthread.h>
#include <xcb/xcb.h>
#include <cairo-xcb.h>
#include <mutex>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <memory>
#include <vector>
#include <imm.h>
#include <countmutex.h>
#include "SImContext.h"
#include "sdc.h"
#include "SRwLock.hpp"
#include "uimsg.h"
#include "atoms.h"
#include "STrayIconMgr.h"
#include "cursormgr.h"

inline HWND hwndFromXcb(xcb_window_t id)
{
    return reinterpret_cast<HWND>(static_cast<uintptr_t>(id));
}

inline xcb_window_t xcbFromHwnd(HWND hwnd)
{
    return static_cast<xcb_window_t>(reinterpret_cast<uintptr_t>(hwnd));
}


struct TimerInfo
{
    UINT_PTR id;
    HWND hWnd;
    UINT elapse;
    UINT fireRemain;
    TIMERPROC proc;
};

struct PaintInfo{
  bool bDelayPaint;
  uint64_t tsPaint;
};

struct hook_table;

struct IEventChecker {
    virtual bool checkEvent(xcb_generic_event_t* e) const = 0;
};

class SKeyboard;
class SClipboard;
class _Window;

class SConnection {
    friend class SClipboard;
  public:
    enum NetWmState
    {
        NetWmStateAbove = 0x1,
        NetWmStateBelow = 0x2,
        NetWmStateFullScreen = 0x4,
        NetWmStateMaximizedHorz = 0x8,
        NetWmStateMaximizedVert = 0x10,
        NetWmStateModal = 0x20,
        NetWmStateStaysOnTop = 0x40,
        NetWmStateDemandsAttention = 0x80,
        NetWMStateFocus = 0x100,
    };

    enum {
        TM_CARET = -100, //timer for caret blink
        TS_CARET = 500,//default caret blink elapse, 500ms
        TM_FLASH = -101, //timer for flash window
        TM_DELAY = -102, //timer for delay WM_PAINT message
        TM_HOVERDELAY = -50,
    };

    SConnection(int screenNum);
    ~SConnection();

  public:
    struct hook_table *m_hook_table;
    xcb_connection_t *connection = nullptr;
    xcb_screen_t *screen = nullptr;
    const xcb_setup_t *m_setup = nullptr;
    xcb_visualtype_t * rgba_visual=nullptr;
    int  m_forceDpi=-1;
    // cairo device (cairo_xcb_connection_t) shared by all surfaces created
    // on this X connection; finished explicitly before xcb_disconnect so
    // cairo's xcb fonts/screens caches are released while the connection
    // is still valid.
    cairo_device_t *m_cairoDevice = nullptr;
    SAtoms atoms;
  public:
    SHORT GetKeyState(int vk);
    BOOL GetKeyboardState(PBYTE lpKeyState);
    SHORT GetAsyncKeyState(int vk);
    UINT MapVirtualKey(UINT uCode, UINT uMapType) const;
  public:
      UINT GetDoubleClickTime() const {
          return m_tsDoubleSpan;
      }
      LONG GetMsgTime() const;
      DWORD GetMsgPos() const;

    DWORD GetQueueStatus(UINT flags);
    bool waitMsg(UINT timout=INFINITE);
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
    HCURSOR SetCursor(HWND hWnd,HCURSOR cursor);
    HCURSOR GetCursor();
    BOOL DestroyCursor(HCURSOR cursor);

    void SetTimerBlock(bool bBlock)
    {
        m_bBlockTimer = bBlock;
    }

    HWND GetActiveWnd() const;
    BOOL SetActiveWindow(HWND hWnd);

    HWND WindowFromPoint(POINT pt, HWND hWnd) const;
    
    BOOL IsWindow(HWND hWnd) const;

    void SetWindowPos(HWND hWnd,int x,int y) const;
    void SetWindowSize(HWND hWnd,int cx,int cy) const;

    // 窗口几何策略：默认位置按缓存短路、尺寸原样下发（见 wnd.cpp WM_WINDOWPOSCHANGED）。
    bool NeedApplyWindowPos(HWND, int x, int y, const RECT &rc) const
    { return x != rc.left || y != rc.top; }
    // 尺寸未变则不下发到原生窗口（缓存可信），等价于原 wnd.cpp 的公共短路。
    bool NeedApplyWindowSize(HWND, int &cx, int &cy, const RECT &rc) const
    { return cx != rc.right - rc.left || cy != rc.bottom - rc.top; }
    
    BOOL MoveWindow(HWND hWnd, int x, int y, int cx, int cy) const;

    BOOL GetCursorPos(LPPOINT ppt) const;

    // 记录输入事件（如托盘图标点击）本身携带的全局光标位置。指针位于 X 服务器
    // 不可见的区域（如 Wayland 原生面板）或收到合成事件时，xcb_query_pointer 会
    // 停留在上一次已知位置，GetCursorPos 在该记录的有效期内优先返回它。
    void SetCursorPosHint(POINT pt);

    int GetDpi(BOOL bx) const;

    void KillWindowTimer(HWND hWnd);

    HWND GetForegroundWindow();
    BOOL SetForegroundWindow(HWND hWnd);
    BOOL BringWindowToTop(HWND hWnd);
    BOOL SetWindowOpacity(HWND hWnd, BYTE byAlpha);
    BOOL SetWindowRgn(HWND hWnd, HRGN hRgn);
    HKL  ActivateKeyboardLayout(HKL hKl);
    // 键盘布局（HKL）抽象：经 XKB group 暴露给上层 Win32 API
    HKL  GetKeyboardLayout(DWORD idThread);
    UINT GetKeyboardLayoutList(int nBuff, HKL *lpList);

    HBITMAP GetDesktopBitmap(){return m_deskBmp;}

    HWND GetFocus() const {
        return m_hFocus;
    }
    BOOL SetFocus(HWND hWnd);

    BOOL IsDropTarget(HWND hWnd);

    BOOL FlashWindowEx(PFLASHWINFO info);
    void changeNetWmState(HWND hWnd, bool set, xcb_atom_t one, xcb_atom_t two);
    int OnGetClassName(HWND hWnd, LPSTR lpClassName, int nMaxCount);
    BOOL OnSetWindowText(HWND hWnd, _Window *wndObj, LPCSTR lpszString);
    int OnGetWindowTextLengthA(HWND hWnd);
    int OnGetWindowTextLengthW(HWND hWnd);
    int OnGetWindowTextA(HWND hWnd, char *buf, int bufLen);
    int OnGetWindowTextW(HWND hWnd,wchar_t *buf,int bufLen);
    HWND OnFindWindowEx(HWND hParent, HWND hChildAfter, LPCSTR lpClassName, LPCSTR lpWindowName);
    BOOL OnEnumWindows(HWND hParent, HWND hChildAfter,WNDENUMPROC lpEnumFunc, LPARAM lParam);
    HWND OnGetAncestor(HWND hwnd,UINT gaFlags);

    cairo_surface_t * CreateWindowSurface(HWND hWnd,int cx, int cy);
    cairo_surface_t * ResizeSurface(cairo_surface_t *surface,HWND hWnd, int width, int height);
    
    void SendSysCommand(HWND hWnd,int nCmd);
    BOOL EnableWindow(HWND hWnd, BOOL bEnable);
    BOOL IsIconic(HWND hWnd);
    BOOL IsZoomed(HWND hWnd);
    int ShowCursor(BOOL bShow);

    UINT GetRawInputDeviceList(
            _Out_writes_opt_(*puiNumDevices) PRAWINPUTDEVICELIST pRawInputDeviceList,
            _Inout_ PUINT puiNumDevices,
            _In_ UINT cbSize);
    UINT GetRawInputDeviceInfoA(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize);
    UINT GetRawInputDeviceInfoW(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize);

  public:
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
    BOOL SetCaretPos(int X,int Y);
    BOOL GetCaretPos(LPPOINT lpPoint);
    const CaretInfo* GetCaretInfo() const {
        return &m_caretInfo;
    }
    void SetCaretBlinkTime(UINT blinkTime);
    UINT GetCaretBlinkTime() const {
        return m_caretBlinkTime;
    }

    void GetWorkArea(HMONITOR hMonitor,RECT* prc) const;

    // ---- 多显示器支持（XCB RANDR）----
    // HMONITOR = xcb_randr_crtc_t（驱动一个活跃显示输出的 CRTC id，恒非 0）。
    // RANDR 不可用时退化为"整屏 = 单台显示器"，HMONITOR = xcb_screen_t*。
    // 坐标约定：X 根窗口坐标系即全局桌面坐标（主屏左上为原点、y 向下），
    // 与 Win32 全局坐标一致，无需翻转。
    int GetMonitorCount() const;
    HMONITOR GetMonitor(int index) const;
    HMONITOR GetPrimaryMonitor() const;
    bool GetMonitorRect(HMONITOR hMonitor, RECT *prc) const;
    bool GetMonitorWorkRect(HMONITOR hMonitor, RECT *prc) const;
    bool IsPrimaryMonitor(HMONITOR hMonitor) const;
    HMONITOR MonitorFromPoint(POINT pt, DWORD dwFlags) const;
    HMONITOR MonitorFromRect(LPCRECT lprc, DWORD dwFlags) const;
    HMONITOR MonitorFromWindow(HWND hWnd, DWORD dwFlags) const;
public:
    SClipboard* getClipboard() {
        return m_clipboard;
    }

    BOOL EmptyClipboard();

    BOOL IsClipboardFormatAvailable(UINT format);

    BOOL OpenClipboard(HWND hWndNewOwner);

    BOOL CloseClipboard();

    HWND GetClipboardOwner();

    HANDLE GetClipboardData(UINT uFormat);

    HANDLE SetClipboardData(UINT uFormat, HANDLE hMem);

  public:
      bool hasXFixes() const { return xfixes_first_event > 0; }
      STrayIconMgr* GetTrayIconMgr() { return m_trayIconMgr; }

      void EnableDragDrop(HWND hWnd, BOOL enable);
      void SendXdndStatus(HWND hTarget, HWND hSource, BOOL accept, DWORD dwEffect);
      void SendXdndFinish(HWND hTarget, HWND hSource, BOOL accept, DWORD dwEffect);
      xcb_atom_t clipFormat2Atom(UINT uFormat);
      uint32_t atom2ClipFormat(xcb_atom_t atom);
      std::shared_ptr< std::vector<char>> readSelection(bool bXdnd,uint32_t fmt);

      HWND OnWindowCreate(_Window *wnd,CREATESTRUCT *cs,int depth);
      void OnWindowDestroy(HWND hWnd,_Window *wnd);
      void SetWindowVisible(HWND hWnd, _Window *wnd, BOOL bVisible, int nCmdShow);
      void SetParent(HWND hWnd, _Window *wnd,HWND parent);
      void SendExposeEvent(HWND hWnd, LPCRECT rc,BOOL bForce=FALSE);
      void SetWindowMsgTransparent(HWND hWnd,_Window * wndObj,BOOL bTransparent);
      void AssociateHIMC(HWND hWnd,_Window *wndObj,HIMC hIMC);

    void UpdateWindowIcon(HWND hWnd, _Window * wndObj);
    int GetScreenWidth(HMONITOR hMonitor) const;
    int GetScreenHeight(HMONITOR hMonitor) const;
    HWND GetScreenWindow() const;

    uint32_t GetVisualID(BOOL bScreen) const;
    uint32_t GetCmap() const;
    void SetZOrder(HWND hWnd, _Window * wndObj,HWND hWndInsertAfter);
    void OnStyleChanged(HWND hWnd, _Window* wndObj,DWORD oldStyle,DWORD newStyle);
    void OnExStyleChanged(HWND hWnd, _Window* wndObj,DWORD oldStyle,DWORD newStyle);
    void SendClientMessage(HWND hWnd, uint32_t type, uint32_t *data, int len);
    uint32_t GetIpcAtom() const {
        return atoms.WM_WIN4XCB_IPC;
    }
    DWORD GetWndProcessId(HWND hWnd);
    HWND WindowFromPoint(POINT pt);
    BOOL GetClientRect(HWND hWnd, RECT *pRc);
    BOOL IsWindowVisible(HWND hWnd);
    HWND GetWindow(HWND hWnd, _Window *wndObj,UINT uCmd);
    UINT RegisterMessage(LPCSTR lpString);
    UINT RegisterClipboardFormatA(LPCSTR lpString);
    BOOL NotifyIcon(DWORD dwMessage, PNOTIFYICONDATAA lpData);
    HMONITOR GetScreen(DWORD dwFlags) const;
    void updateWindow(HWND hWnd, const RECT &rc);
    void commitCanvas(HWND hWnd, const RECT &rc);

    /* ---- 服务端后备存储：一帧 = 一次 CopyArea ------------------------------
     * 每个窗口的画布不直接画到窗口可绘制对象上，而是画在**该窗口自己的**一块
     * X pixmap 上（WndPlatformData::backing，见 wndplatform.h）；一帧结束时
     * commitCanvas() 用**一条** xcb_copy_area 把脏矩形搬到窗口。窗口因此每帧
     * 只被一条请求改写，合成器在两条请求之间采样时只可能看到「上一帧」或
     * 「这一帧」，看不到画到一半的中间态（ClearRect 之后、背景覆盖之前的黑）。
     * pixmap 存在 X 服务端（窗口像素本来就在那儿），客户端内存零增长、也没有
     * 每帧的客户端拷贝；整套机制只在 X11 后端，上层与其它平台完全看不到。
     */
  public:
    void BeforeProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp);
    void AfterProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT res);

    public:
        xcb_timestamp_t getSectionTs();
        void flush() const;

        void sync()
        {
            // from xcb_aux_sync
            xcb_get_input_focus_cookie_t cookie = xcb_get_input_focus(connection);
            free(xcb_get_input_focus_reply(connection, cookie, 0));
        }

        xcb_generic_event_t* checkEvent(int type);

        xcb_generic_event_t* checkEvent(IEventChecker* checker);

        BOOL IsScreenComposited() const {
            return m_bComposited;
        }
  private:
    HWND _QueryActiveWindow();
    xcb_window_t _findAppChild(xcb_window_t deco_wnd);
    bool IsApplicationWindow(xcb_window_t window);
    bool IsDecorationWindow(xcb_window_t window);
    HWND GetWndSibling(HWND hParent, HWND hWnd, BOOL bNext);
    xcb_window_t _GetParent(xcb_window_t hwnd);
    xcb_window_t _GetRoot(xcb_window_t hwnd);
    int _waitMutliObjectAndMsg(const HANDLE *handles, int nCount, DWORD timeout, DWORD dwWaitMask);
    BOOL _onEnumWindows(HWND hParent, HWND hChildAfter,WNDENUMPROC lpEnumFunc, LPARAM lParam,BOOL bIncludeDescendants,BOOL &bContinue);
    void readXResources();
    void initializeXFixes();
    void clearSystemCursor();
    bool event2Msg(bool bTimeout, int elapse, uint64_t ts);
    void OnFocusChanged(HWND hFocus);
    void OnActiveChange(HWND hWnd);
    bool existTimer(HWND hWnd, UINT_PTR id) const;
    xcb_cursor_t createXcbCursor(HCURSOR cursor);
    uint32_t netWmStates(HWND hWnd);
    void updateWmclass(HWND hWnd, _Window *wndObj);
    DWORD XdndAction2Effect(xcb_atom_t action);

    xcb_atom_t XdndEffect2Action(DWORD dwEffect);

    bool pushEvent(xcb_generic_event_t *e);

    // m_mutex4Msg must be held by the caller. When a window moves, shift the
    // client coordinates of every queued mouse message belonging to it so the
    // messages stay correct without being re-converted from screen coords at
    // dispatch time. Called both from ConfigureNotify and from SetWindowPos:
    // X11 reports the real move asynchronously, which is too late for an
    // app-driven timer drag that consumes already-queued motion events.
    void shiftQueuedMouseClientPos(HWND hWnd, int dx, int dy) const;

    static void *readProc(void *p);
    void _readProc();

    void updateWorkArea();
    xcb_cursor_t getXcbCursor(HCURSOR cursor);
    void postMsg(Msg *pMsg);
    uint32_t GetDoubleClickSpan();
  private:
    static void xim_commit_string(xcb_xim_t *im, xcb_xic_t ic, uint32_t flag, char *str,
      uint32_t length, uint32_t *keysym, size_t nKeySym,
      void *user_data);
    static void xim_forward_event(xcb_xim_t *im, xcb_xic_t ic, xcb_key_press_event_t *event,
        void *user_data);
    static void xim_open_callback(xcb_xim_t *im, void *user_data);
    static void xim_create_ic_callback(xcb_xim_t *im, xcb_xic_t new_ic, void *user_data);
    static void xim_logger(const char *fmt, ...);
  private:
    std::mutex m_mutex4Evt;
    std::list<xcb_generic_event_t *> m_evtQueue;

    mutable CountMutex m_mutex4Msg;
    mutable std::list<Msg *> m_msgQueue;
    xcb_timestamp_t m_tsSelection;
    xcb_timestamp_t m_tsPrevPress[3]={-1u,-1u,-1u};    
    xcb_timestamp_t m_tsDoubleSpan = 400;

    std::list<Msg *> m_msgStack; // msg stack that are handling
    std::list<CbTask *> m_lstCallbackTask;

    mutable Msg *m_msgPeek;
    mutable bool m_bMsgNeedFree;
    std::thread m_trdEvtReader;
    std::atomic<bool> m_bQuit;

    std::list<TimerInfo> m_lstTimer;
    bool m_bBlockTimer;
    uint64_t m_tsLastMsg=-1;
    // last pointer position (root coords) seen in X events, updated in
    // event2Msg. Used to avoid a synchronous xcb_query_pointer round trip
    // when synthesizing WM_TIMER. Only touched by this connection's UI thread.
    POINT m_ptCursorCache={0,0};
    bool m_bCursorCache=false;
    // 最近一次由输入事件（托盘图标点击等）记录的全局光标位置，仅在记录后的
    // 短时间内由 GetCursorPos 使用，见 SetCursorPosHint。
    mutable POINT m_ptCursorHint={0,0};
    mutable bool m_bCursorHint=false;
    mutable uint64_t m_tsCursorHint=0;
    mutable std::mutex m_mutexCursorHint;
    HDC m_deskDC;
    HBITMAP m_deskBmp;

    HWND m_hWndCapture;
    HWND m_hWndLastMouseMove;
    HWND m_hWndActive;
    HWND m_hFocus;
    /* 已经请求激活、但当时窗口还没真正映射（map 请求被 WM 接管）的窗口。
     * 等 MapNotify 到了再补一次 XSetInputFocus，避免对未映射窗口设焦点得到
     * BadMatch。0 表示没有待处理的激活。 */
    HWND m_hWndPendingFocus = 0;

    xcb_window_t m_setting_owner=0;
    std::map<HCURSOR, xcb_cursor_t> m_sysCursor;
    std::map<HWND,HCURSOR>          m_wndCursor;
    std::map<HWND,HWND>  m_mapFocus;  //map of focus window, key is the active window, value is the window that receive key input, used for restore focus when active window changed
    SKeyboard *m_keyboard;
    SClipboard* m_clipboard;
    STrayIconMgr* m_trayIconMgr;

    HANDLE m_evtSync;
    int m_wakeupPipe[2] = {-1, -1};  // Pipe for waking up event reader thread (m_wakeupPipe[0]=read, m_wakeupPipe[1]=write)
    tid_t m_tid;
    HKL   m_hkl = 0;
    xcb_xim_t *m_xim;

    CaretInfo m_caretInfo;
    UINT m_caretBlinkTime = TS_CARET;
    BOOL m_bComposited = FALSE;
    RECT m_rcWorkArea = {};
    uint32_t xfixes_first_event = 0;
    int m_cursorCount = 1;//default cursor is visible
};

class SConnMgr {
    swinx::SRwLock m_rwLock;
    std::map<tid_t, SConnection *> m_conns;
    HANDLE m_hHeap;

    friend class SConnection;

  public:
    static SConnMgr *instance();

  public:
    SConnection *getConnection(tid_t tid = 0, int screenNum = 0);
    HANDLE getProcessHeap(){
        return m_hHeap;
    }
  private:
    void removeConn(SConnection *pObj);

    SConnMgr();
    ~SConnMgr();
};

#endif //_SCONN_H_