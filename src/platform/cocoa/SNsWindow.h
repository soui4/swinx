#ifndef _SNSWINDOW_H_
#define _SNSWINDOW_H_

#include <ctypes.h>
#include <string>
#include "SConnBase.h"

HWND createNsWindow(HWND hParent,DWORD dwStyle,DWORD dwExStyle, BOOL bAutoDbkClick, LPCSTR pszTitle, int x,int y,int cx,int cy, SConnBase *pListener);
void closeNsWindow(HWND hWnd);
BOOL IsNsWindow(HWND hWnd);
BOOL showNsWindow(HWND hWnd,int nCmdShow);
BOOL setNsWindowPos(HWND hWnd, int x, int y);
BOOL setNsWindowSize(HWND hWnd, int cx, int cy);
HWND getNsWindow(HWND hWnd, int code);
BOOL setNsActiveWindow(HWND hWnd);
HWND getNsActiveWindow();

BOOL setNsFocusWindow(HWND hWnd);
HWND getNsFocusWindow();
void invalidateNsWindow(HWND hWnd, LPCRECT rc);
BOOL isNsWindowVisible(HWND hWnd);
BOOL getNsWindowRect(HWND hWnd, RECT *rc);
HWND hwndFromPoint(HWND hWnd,POINT pt);
BOOL setNsWindowZorder(HWND hWnd, HWND hWndInsertAfter);
BOOL setNsWindowCapture(HWND hWnd);
BOOL releaseNsWindowCapture(HWND hWnd);
BOOL setNsWindowAlpha(HWND hWnd,BYTE byAlpha);
BYTE getNsWindowAlpha(HWND hWnd);

HWND getNsForegroundWindow();
BOOL setNsForegroundWindow(HWND hWnd);
BOOL setNsWindowToTop(HWND hWnd);
BOOL setNsMsgTransparent(HWND hWnd,BOOL bTransparent);
void updateNsWindow(HWND hWnd, const RECT &rc);
BOOL sendNsSysCommand(HWND hWnd, int nCmd) ;
BOOL setNsWindowIcon(HWND hWnd, HICON hIcon, BOOL bBigIcon);
BOOL setNsParent(HWND hWnd, HWND hParent);
BOOL flashNsWindow(HWND hwnd,
        DWORD dwFlags,
        UINT uCount,
        DWORD dwTimeout);
BOOL isNsDropTarget(HWND hWnd);
BOOL setNsDropTarget(HWND hWnd, BOOL bEnable);

BOOL setNsWindowCursor(HWND hWnd, HCURSOR cursor);

struct IDataObject;
struct IDropSource;
HRESULT doNsDragDrop(IDataObject *pDataObject,
                          IDropSource *pDropSource,
                          DWORD dwOKEffect,
                          DWORD *pdwEffect);
BOOL getNsCursorPos(LPPOINT ppt);

int getNsDpi(bool bx);

HWND findNsKeyWindow();

BOOL setNsWindowRgn(HWND hWnd, const RECT *prc, int nCount);
int  getNsWindowId(HWND hWnd);
BOOL enableNsWindow(HWND hWnd, BOOL bEnable);
void enableNsWindowIme(HWND hWnd, BOOL bEnable);
BOOL isNsWindowEnableIme(HWND hWnd);

void setNsWindowToolWindow(HWND hWnd, BOOL bToolWindow);

// 标记窗口由 NSOpenGLContext 直绘：isOpaque 返回 YES，且 drawRect 不再依赖
// CGContext（AppKit 显示周期里 GL 视图拿不到它），否则 GL 帧会被擦成透明。
void setNsWindowGLDirect(HWND hWnd, BOOL bDirect);

BOOL isNsWindowMinimized(HWND hWnd);
BOOL isNsWindowMaximized(HWND hWnd);

// 菜单跟踪期间补发鼠标事件：AppKit 不向非激活应用投递 mouseMoved，状态栏/
// 菜单这类 WS_EX_NOACTIVATE 窗口收不到 hover；点击其它应用时本进程也收不到
// 消息，菜单无法关闭。实现见 SNsWindow.mm。
extern "C" void swinxBeginMenuTracking(HWND hMenu);
extern "C" void swinxEndMenuTracking(HWND hMenu);
// 菜单模态循环的定时器里调用：按当前光标位置给菜单窗口补发 WM_MOUSEMOVE。
// 非激活应用既收不到 AppKit 的 mouseMoved，全局监视也收不到落在本进程窗口
// 上的移动事件，只能轮询光标位置来驱动 hover / 子菜单弹出。
extern "C" void swinxMenuPumpHover();

#endif//_SNSWINDOW_H_