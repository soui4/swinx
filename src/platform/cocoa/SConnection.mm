#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#import <Foundation/Foundation.h>
#import <objc/runtime.h>
#import <objc/NSObjCRuntime.h>
#include <mutex>
#include "SwinxUtils.h"
#include <algorithm>
#include <MacTypes.h>
#include <memory>
#include <map>
#include <fontconfig/fontconfig.h>
#include "SNsWindow.h"
#include "SConnection.h"
#include <synhandle.h>
#include <sdc.h>
#include <imm.h>
#include <wndobj.h>
#include <log.h>
#include "os_state.h"
#include "tostring.h"
#include "STrayIconMgr.h"
#include "keyboard.h"
#include "atoms.h"

using namespace swinx;

#define kLogTag "connection"

// SetCursorPosHint 记录的坐标只在这么短时间内覆盖实时查询结果：足够覆盖
// 托盘回调派发的延迟，又不会在用户随后移动鼠标后继续返回旧位置。
static const uint64_t CURSOR_HINT_TIMEOUT = 500;

// 1. 定义自定义事件类型（确保唯一性）
static const NSEventType kFDReadyEventType = NSEventTypeApplicationDefined;
static const NSEventType kDummyEventType = NSEventTypeApplicationDefined;
static const NSInteger kDummyEventSubtype = 200; // 自定义子类型
static const NSInteger kFDReadyEventSubtype = 100; // 自定义子类型

// 返回 SOUI 窗口自己的宿主 NSWindow（定义在 SNsWindow.mm，因 SNsWindow
// 类接口仅在该文件可见，故经由此转发而不是直接访问 view 的 window 属性）
NSWindow *getNsHostWindow(HWND hWnd);


#if defined(CAIRO_HAS_QUARTZ_FONT) && CAIRO_HAS_QUARTZ_FONT

BOOL macos_register_font(const char *utf8Path) {
    @autoreleasepool {
        // 1. 将UTF-8路径转换为NSString
        NSString *path = [NSString stringWithUTF8String:utf8Path];
        if (!path) {
            SLOG_STMI()<<"Invalid UTF-8 path="<<utf8Path;
            return NO;
        }
        
        // 2. 创建文件URL
        NSURL *fontURL = [NSURL fileURLWithPath:path];
        if (!fontURL) {
            SLOG_STMI()<<"create fileURL failed, path="<<utf8Path;
            return NO;
        }
        
        CFErrorRef error= NULL;
        // 4. 注册字体(仅当前进程有效)
        BOOL success = CTFontManagerRegisterFontsForURL((__bridge CFURLRef)fontURL, 
                                                     kCTFontManagerScopeProcess, 
                                                     &error);
        BOOL ret = success;
        if (!success) {
            CFIndex errorCode = CFErrorGetCode(error);
            if (errorCode != kCTFontManagerErrorAlreadyRegistered){
                CFStringRef errorDescription = CFErrorCopyDescription(error);
                if(errorDescription){
                    SLOG_STMW() << "Failed to register font: " << utf8Path << " error="<< CFStringGetCStringPtr(errorDescription, kCFStringEncodingUTF8);
                    CFRelease(errorDescription);
                }else{
                    SLOG_STMW() << "Failed to register font: " << utf8Path;
                }
            }else{
                ret = YES;
            }
            CFRelease(error);
        }
        return ret;
    }
}
#endif


extern "C"   BOOL WINAPI GetAppleBundlePath(char *path, int maxLen){
    @autoreleasepool {
        NSString *bundlePath = [[NSBundle mainBundle] bundlePath];
        if (bundlePath.length >= maxLen)
            return FALSE;
        [bundlePath getCString:path maxLength:maxLen encoding:NSUTF8StringEncoding];
        return TRUE;
    }
}

// 注：本文件原有的 ConvertNSRect/ConvertNSPoint/RevertNSRect 副本与
// wndpos2nsclient 已删除——前者按"所在屏高度"翻转的坐标约定与 swinx 全局
// 物理像素约定（主屏高度 H1 翻转，见 SNsWindow.mm 的同名函数）不一致，
// 后者自引入起无任何调用方。窗口坐标换算统一走 SNsWindow.mm 的实现。

static RECT NSRectToRECT(NSRect rect)
{
    RECT r;
    r.left = rect.origin.x;
    r.top = rect.origin.y;
    r.right = rect.origin.x + rect.size.width;
    r.bottom = rect.origin.y + rect.size.height;
    return r; 
}
int SConnection::GetDisplayBounds(int displayIndex, RECT *rect)
{
    assert(rect);
    @autoreleasepool{
        NSArray<NSScreen*> *screens = [NSScreen screens];
        if(displayIndex >= [screens count])
            return -1;
        NSScreen *screen = [screens objectAtIndex:displayIndex];
        NSRect nsrc = [screen frame];
        *rect = NSRectToRECT(nsrc);
        return 0;
    }
}


int SConnection::GetRectDisplayIndex(int x, int y, int w, int h)
{
    RECT rcSrc={x,y,x+w,y+h};
    RECT rcInterMax={0};
    int  rcMaxArea= 0;
    int closest = -1;

    @autoreleasepool{
        NSArray<NSScreen*> *screens = [NSScreen screens];
        for (int i = 0; i < [screens count]; ++i) {
            NSScreen *screen = [screens objectAtIndex:i];
            NSRect rect = [screen frame];
            RECT rcDisplay = NSRectToRECT(rect);
            RECT rcInter;
            IntersectRect(&rcInter, &rcSrc, &rcDisplay);
            int area = (rcInter.right - rcInter.left) * (rcInter.bottom - rcInter.top);
            if(area > rcMaxArea){
                rcMaxArea = area;
                closest = i;
            } 
        }
    }
    return closest;
}


SConnection::SConnection(int screenNum)
:m_bQuit(false)
,m_bBlockTimer(false)
{
  swinx::init(this);
  m_tid = GetCurrentThreadId();
  m_clipboard = new SClipboard();
  m_trayIconMgr = new STrayIconMgr();
    m_deskDC = new _SDC(0);
    m_deskBmp = CreateCompatibleBitmap(m_deskDC, 1, 1);
    SelectObject(m_deskDC, m_deskBmp);
    memset(&m_caretInfo, 0, sizeof(m_caretInfo));
}

SConnection::~SConnection() {
  std::unique_lock<CountMutex> lock(m_mutex);
  delete m_clipboard;
  delete m_trayIconMgr;
  for (auto it = m_msgStack.rbegin(); it != m_msgStack.rend(); it++) {
    delete *it;
  }
  m_msgStack.clear();
  if (m_msgPeek && m_bMsgNeedFree) {
    delete m_msgPeek;
    m_msgPeek = nullptr;
  }
  for (auto &msg : m_msgQueue) {
    delete msg;
  }
  m_msgQueue.clear();
  DeleteDC(m_deskDC);
  DeleteObject(m_deskBmp);
  if (m_desktopWindow) {
    WndMgr::freeWindow((HWND)(void *)m_desktopWindow);
    m_desktopWindow = NULL;
  }
  swinx::shutdown();
}

static bool isKeyPressed(uint16_t keyCode) {
    //todo:hjx
    UINT vKey = convertKeyCodeToVK(keyCode);
    return Keyboard::instance().getKeyState(vKey) & 0x8000;
}


SHORT SConnection::GetKeyState(int vk) {
    @autoreleasepool{
        switch(vk){
            case VK_LBUTTON:
                return [NSEvent pressedMouseButtons] & (1<<0) ? 0x8000 : 0;
            case VK_RBUTTON:
                return [NSEvent pressedMouseButtons] & (1<<1) ? 0x8000 : 0;
            case VK_MBUTTON:
                return [NSEvent pressedMouseButtons] & (1<<2) ? 0x8000 : 0;
            case VK_SHIFT:
                return [NSEvent modifierFlags] & NSShiftKeyMask ? 0x8000 : 0;
            case VK_CONTROL:
                return [NSEvent modifierFlags] & NSControlKeyMask ? 0x8000 : 0;
            case VK_MENU:
                return [NSEvent modifierFlags] & NSAlternateKeyMask ? 0x8000 : 0;
            case VK_CAPITAL:
                return [NSEvent modifierFlags] & NSAlphaShiftKeyMask ? 0x8000 : 0;
            case VK_LWIN:
            case VK_RWIN:
                return [NSEvent modifierFlags] & NSCommandKeyMask ? 0x8000 : 0;
            default:
                return isKeyPressed(convertVKToKeyCode(vk)) ? 0x8000 : 0;
        }
    }
    return 0;
}

bool SConnection::GetKeyboardState(PBYTE lpKeyState) {
    Keyboard::instance().getKeyboardState(lpKeyState);
    lpKeyState[VK_LBUTTON]=GetKeyState(VK_LBUTTON) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_RBUTTON]=GetKeyState(VK_RBUTTON) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_MBUTTON]=GetKeyState(VK_MBUTTON) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_SHIFT]=GetKeyState(VK_SHIFT) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_CONTROL]=GetKeyState(VK_CONTROL) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_MENU]=GetKeyState(VK_MENU) & 0x8000 ? 0x80 : 0;
    lpKeyState[VK_CAPITAL]=GetKeyState(VK_CAPITAL) & 0x8000 ? 0x80 : 0;
    return TRUE;
}

SHORT SConnection::GetAsyncKeyState(int vk) {
    return GetKeyState(vk);
}

UINT SConnection::MapVirtualKey(UINT uCode, UINT type) const {
    UINT ret;
    switch (type)
    {
    case MAPVK_VK_TO_VSC_EX:
    case MAPVK_VK_TO_VSC:
    {
        ret = convertVKToKeyCode(uCode);
        break;
    }
    case MAPVK_VSC_TO_VK:
    case MAPVK_VSC_TO_VK_EX:
    {
        ret = convertKeyCodeToVK(uCode);
        break;
    }
    case MAPVK_VK_TO_CHAR:
    {
        UINT scanCode = convertVKToKeyCode(uCode);
        ret = scanCodeToChar(scanCode,0);
        break;
    }
    default:
        // FIXME_(keyboard)("unknown type %d\n", type);
        return 0;
    }
    return ret;
}

UINT SConnection::GetDoubleClickTime() const {
    @autoreleasepool{
        return [NSEvent doubleClickInterval]*1000;
    }
}

LONG SConnection::GetMsgTime() const {
  if(m_msgPeek){
    return m_msgPeek->time;
  }else{
    return 0;
  }
}

DWORD SConnection::GetMsgPos() const {
  if(m_msgPeek){
    return MAKELONG(m_msgPeek->pt.x, m_msgPeek->pt.y);
  }else{
    return 0;
  }
}

DWORD SConnection::GetQueueStatus(UINT flags) {
    std::unique_lock<CountMutex> lock(m_mutex);
    if((flags & QS_ALLINPUT) == QS_ALLINPUT)
    {
        return MAKELONG(m_msgQueue.size(), 0);
    }
    DWORD ret = 0;
    for (auto it : m_msgQueue)
    {
        switch (it->message)
        {
        case WM_PAINT:
            if (flags & QS_PAINT)
            {
                ret = MAKELONG(0, it->message);
            }
            break;
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYDOWN:
        case WM_SYSKEYUP:
            if (flags & QS_KEY)
            {
                ret = MAKELONG(0, it->message);
            }
            break;
        case WM_MOUSEMOVE:
        case WM_MOUSEHOVER:
        case WM_MOUSELEAVE:
            if (flags & QS_MOUSEMOVE)
            {
                ret = MAKELONG(0, it->message);
            }
            break;
        case WM_TIMER:
            if (flags & QS_TIMER)
            {
                ret = MAKELONG(0, it->message);
            }
            break;
        default:
            if (it->message >= WM_LBUTTONDOWN && it->message <= WM_XBUTTONDBLCLK && (flags & QS_MOUSEBUTTON))
            {
                ret = MAKELONG(0, it->message);
            }
            if (it->msgReply)
            {
                if (it->msgReply->GetType() == MT_POST && flags & QS_POSTMESSAGE)
                {
                    ret = MAKELONG(0, it->message);
                }
                else if (it->msgReply->GetType() == MT_SEND && flags & QS_SENDMESSAGE)
                {
                    ret = MAKELONG(0, it->message);
                }
            }
            if (flags & QS_ALLPOSTMESSAGE)
            {
                ret = MAKELONG(0, it->message);
            }
            break;
        }
        if (ret != 0)
            break;
    }
    return ret;
}


bool SConnection::waitMsg(UINT timeOut) {
    if (!m_bBlockTimer)
    {
        std::unique_lock<CountMutex> lock(m_mutex);
        for (auto &it : m_lstTimer)
        {
            timeOut = std::min(timeOut, it.fireRemain);
        }
    }
    updateMsgQueue(timeOut);
    std::unique_lock<CountMutex> lock(m_mutex);
    return !m_msgQueue.empty();
}

static void setupFDMonitoring(NSMutableArray *fdSources,int fds[], int fdCount) {
    for (int i = 0; i < fdCount; i++) {
        int fd = fds[i];
        dispatch_source_t source = dispatch_source_create(
            DISPATCH_SOURCE_TYPE_READ,
            fd,
            0,
            dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0)
        );
        dispatch_source_set_event_handler(source, ^{
            NSEvent *event = [NSEvent otherEventWithType:kFDReadyEventType
                                              location:NSZeroPoint
                                         modifierFlags:0
                                             timestamp:0
                                          windowNumber:0
                                               context:nil
                                               subtype:kFDReadyEventSubtype
                                                 data1:i // 传递 fd
                                                 data2:0];
            
            [NSApp postEvent:event atStart:NO];
        });
        dispatch_resume(source);
        [fdSources addObject:source];
    }
}


void SConnection::postMsg(Msg *pMsg){
  std::unique_lock<CountMutex> lock(m_mutex);
  m_msgQueue.push_back(pMsg);
  stopEventWaiting();
}

void SConnection::stopEventWaiting(){
  @autoreleasepool{
      NSEvent *event = [NSEvent otherEventWithType:kDummyEventType
                                        location:NSZeroPoint
                                   modifierFlags:0
                                       timestamp:0
                                    windowNumber:0
                                         context:nil
                                         subtype:kDummyEventSubtype
                                           data1:0
                                           data2:0];
      [NSApp postEvent:event atStart:NO]; // atStart:NO 表示插入队列尾部
  }
}

static NSEvent *nextEvent(NSDate *timeoutDate, SConnection *connection) {
    NSEvent *nsEvent = [NSApp nextEventMatchingMask:NSEventMaskAny
                                          untilDate:timeoutDate
                                             inMode:NSDefaultRunLoopMode
                                            dequeue:YES];
    if (nsEvent == nil)
      return nil;
    NSInteger eventType = nsEvent.type;
    if (eventType == NSEventTypeMouseMoved && connection->GetCapture() == NULL) {
      NSPoint mouseLocation = [nsEvent locationInWindow];
      if (nsEvent.window != nil) {
        mouseLocation = [nsEvent.window convertPointToScreen:mouseLocation];
      }
      static __weak NSWindow *lastHitWeak = nil;
      // find the window by its mouse location
      @autoreleasepool{
      NSWindow *lastHit = lastHitWeak;
      NSWindow *wndHit = nil;
      auto windows = [NSApp windows];
      for (int i = [windows count] - 1; i >= 0; i--) {
        auto window = [windows objectAtIndex:i];
        if(![window isVisible])
          continue;
        NSRect frame = [window frame];
        if (NSPointInRect(mouseLocation, frame)) {
          wndHit = window;
          break;
        }
      }
      if(wndHit != lastHit){
        if(lastHit != nil){
          [lastHit mouseExited:nsEvent];
        }
        if(wndHit != nil){
          [wndHit mouseEntered:nsEvent];
        }
        lastHitWeak = wndHit;
      }
      if (wndHit == nil)
        return nil;
      NSInteger windowNumber = [wndHit windowNumber];
      if (windowNumber != nsEvent.windowNumber) {
        NSPoint ptWnd = [wndHit convertPointFromScreen:(NSPoint)mouseLocation];
        nsEvent = [NSEvent mouseEventWithType:NSMouseMoved
                                     location:ptWnd
                                modifierFlags:0
                                    timestamp:0.0
                                 windowNumber:windowNumber
                                      context:nil
                                  eventNumber:0
                                   clickCount:0
                                     pressure:0.0];
      }
      }
    }
    return nsEvent;
}

int SConnection::waitMutliObjectAndMsg(const HANDLE *handles, int nCount, DWORD to, bool fWaitAll, DWORD dwWaitMask) {
    if(nCount == 0 && (dwWaitMask&QS_ALLINPUT)== QS_ALLINPUT)
    {
        return waitMsg(to) ? WAIT_OBJECT_0 : WAIT_TIMEOUT;
    }
    HANDLE tmpHandles[MAXIMUM_WAIT_OBJECTS] = { 0 };
    int fds[MAXIMUM_WAIT_OBJECTS] = { 0 };
    bool states[MAXIMUM_WAIT_OBJECTS] = { false };
    int nSignals = 0;
    for (int i = 0; i < nCount; i++)
    {
        tmpHandles[i] = AddHandleRef(handles[i]);
        fds[i] = GetSynHandle(tmpHandles[i])->getReadFd();
    }
    DWORD timeout = to;
    if (!m_bBlockTimer) {
      std::unique_lock<CountMutex> lock(m_mutex);
      for (auto &it : m_lstTimer) {
        timeout = std::min(timeout, it.fireRemain);
      }
    }
    BOOL bWakeByMsg = FALSE;
    @autoreleasepool 
    {
        NSMutableArray *fdSources = [NSMutableArray array];
        setupFDMonitoring(fdSources, fds, nCount);
        NSDate *timeoutDate = nil;
        if(timeout == 0)
            timeoutDate = [NSDate distantPast];
        else if(timeout == INFINITE)
            timeoutDate = [NSDate distantFuture];
        else
            timeoutDate = [NSDate dateWithTimeIntervalSinceNow:timeout/1000.0];

        do
        {
            DWORD ts1=GetTickCount();
            NSEvent * nsEvent = nextEvent(timeoutDate, this);
            if(nsEvent == nil)
                break;
            DWORD ts2=GetTickCount();
            DWORD elapse = ts2 - ts1;
            if(timeout!=INFINITE){
              if(timeout>elapse)
              {
                timeout -= elapse;
                timeoutDate = [NSDate dateWithTimeIntervalSinceNow:timeout/1000.0];
              }  
              else{
                timeout = 0;
                timeoutDate = [NSDate distantPast];
              }
            }

            if(nsEvent.type == NSEventTypeAppKitDefined && nsEvent.subtype == NSEventSubtypeApplicationDeactivated){
                //quit menu.
                EndMenu();
                postMsg(0,WM_CANCELMODE,0,0);
            }
            else if(nsEvent.type == kFDReadyEventType && nsEvent.subtype == kFDReadyEventSubtype){
                int ifd = nsEvent.data1;
                states[ifd]=true;
                nSignals++;
                if(nSignals == nCount || !fWaitAll)
                  break;
            }else{
                [NSApp sendEvent:nsEvent];
                [NSApp updateWindows];
                if(dwWaitMask != 0){
                    bWakeByMsg = TRUE;
                    break;
                }
            }
        } while (true);
        //clear fdSources
        for (int i = 0; i < fdSources.count; i++) {
            dispatch_source_t source = [fdSources objectAtIndex:i];
            dispatch_source_cancel(source);
        }
    }

    int ret = bWakeByMsg ? (WAIT_OBJECT_0 + nCount) : WAIT_TIMEOUT;

    for (int i = 0; nSignals && i < nCount; i++)
    {
        if (GetSynHandle(tmpHandles[i])->onWaitDone())
        {
            if(ret == WAIT_TIMEOUT)
                ret = WAIT_OBJECT_0 + i;
            nSignals--;
        }
    }
    for(int i = 0; i < nCount; i++){
        CloseHandle(tmpHandles[i]);
    }
    if (m_bQuit)
        return WAIT_FAILED;
    if (ret == WAIT_TIMEOUT || ret == WAIT_OBJECT_0 + nCount) {
      updateMsgQueue(0);
      if (dwWaitMask != 0) {
        if (GetQueueStatus(dwWaitMask))
          ret = WAIT_OBJECT_0 + nCount;
      }
    }
    return ret;
}

bool SConnection::TranslateMessage(const MSG *pMsg) {
    if (pMsg->message == WM_KEYDOWN || pMsg->message == WM_SYSKEYDOWN)
    {
        uint32_t modifiers = 0;
        if(GetKeyState(VK_SHIFT) & 0x8000)
            modifiers |= shiftKey;
        if(GetKeyState(VK_CONTROL) & 0x8000)
            modifiers |= controlKey;
        if(GetKeyState(VK_MENU) & 0x8000)
            modifiers |= optionKey;
        wchar_t c = scanCodeToChar(HIWORD(pMsg->lParam),modifiers);
        if (c != 0 && !GetKeyState(VK_CONTROL) && !GetKeyState(VK_MENU) && !GetKeyState(VK_LWIN))
        {
            std::unique_lock<CountMutex> lock(m_mutex);
            Msg *msg = new Msg;
            if(c<127)
                msg->message = pMsg->message == WM_KEYDOWN ? WM_CHAR : WM_SYSCHAR;
            else
                msg->message = WM_IME_CHAR;
            msg->hwnd = pMsg->hwnd;
            msg->wParam = c;
            msg->lParam = pMsg->lParam;
            GetCursorPos(&msg->pt);
            postMsg(msg);
            return TRUE;
        }
    }
    return FALSE;
}

extern "C" BOOL EndMenu();

void SConnection::updateMsgQueue(DWORD dwTimeout) {
    // 检测外部程序对 NSPasteboard 的修改（changeCount 变化），
    // 使 AddClipboardFormatListener / WM_CLIPBOARDUPDATE 在 macOS 上生效。
    // 放在获取 m_mutex 之前：通知会 PostMessage -> postMsg 再次锁定 m_mutex。
    if (m_clipboard)
        m_clipboard->pollExternalChange();
    uint64_t ts = GetTickCount64();
    UINT elapse = m_tsLastMsg == -1 ? 0 : (ts - m_tsLastMsg);
    m_tsLastMsg = ts;
    if (!m_bBlockTimer)
    {
        std::unique_lock<CountMutex> lock(m_mutex);
        static const size_t kMaxDalayMsg = 5; // max delay ms for a timer.
        int elapse2 = elapse + std::min(m_msgQueue.size(), kMaxDalayMsg);
        POINT pt;
        GetCursorPos(&pt);
        for (auto &it : m_lstTimer)
        {
            if (it.fireRemain <= elapse2)
            {
                // fire timer event
                Msg *pMsg = new Msg;
                pMsg->hwnd = it.hWnd;
                pMsg->message = WM_TIMER;
                pMsg->wParam = it.id;
                pMsg->lParam = (LPARAM)it.proc;
                pMsg->time = ts;
                pMsg->pt = pt;
                m_msgQueue.push_back(pMsg);
                it.fireRemain = it.elapse;
                dwTimeout = 0;
            }
            else
            {
                it.fireRemain -= elapse;
            }
        }
    }
    @autoreleasepool
    {
        NSDate *timeoutDate = nil;
        if(dwTimeout == 0)
            timeoutDate = [NSDate distantPast];
        else if(dwTimeout == INFINITE)
            timeoutDate = [NSDate distantFuture];
        else
            timeoutDate = [NSDate dateWithTimeIntervalSinceNow:dwTimeout/1000.0];
        do
        {
            DWORD ts1 = GetTickCount();
            NSEvent * nsEvent = nextEvent(timeoutDate, this);
            if(nsEvent == nil)
                break;
            if(nsEvent.type == kFDReadyEventType && nsEvent.subtype == kFDReadyEventSubtype){
                if(dwTimeout != INFINITE && dwTimeout != 0){
                    DWORD ts2 = GetTickCount();
                    if(dwTimeout > (ts2 - ts1))
                    {
                        dwTimeout -= (ts2 - ts1);
                        timeoutDate = [NSDate dateWithTimeIntervalSinceNow:dwTimeout/1000.0];
                    }    
                    else{
                        dwTimeout = 0;
                        timeoutDate = [NSDate distantPast];
                    }
                }
                continue;
            }
            if(nsEvent.type == NSEventTypeAppKitDefined && nsEvent.subtype == NSEventSubtypeApplicationDeactivated){
                //quit menu.
                EndMenu();
                postMsg(0,WM_CANCELMODE,0,0);
            }
            [NSApp sendEvent:nsEvent];
            [NSApp updateWindows];
            break;
        } while (true);
    }
}

bool SConnection::peekMsg(LPMSG pMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) {
    updateMsgQueue(0);
    std::unique_lock<CountMutex> lock(m_mutex);
    { // test for callback task
        auto it = m_lstCallbackTask.begin();
        while (it != m_lstCallbackTask.end())
        {
            auto cur = it++;
            if ((*cur)->TestEvent())
            {
                (*cur)->Release();
                m_lstCallbackTask.erase(cur);
            }
        }
    }
    auto it = m_msgQueue.begin();
    while (it != m_msgQueue.end())
    {
        bool bMatch = TRUE;
        Msg *msg = (*it);
        do
        {
            if (msg->message == WM_QUIT)
                break;
            if (msg->message == WM_TIMER && msg->lParam == 0)
                break;
            if (msg->hwnd != hWnd && hWnd != 0)
            {
                bMatch = FALSE;
                break;
            }
            if (wMsgFilterMin == 0 && wMsgFilterMax == 0)
                break;
            if (wMsgFilterMin <= msg->message && wMsgFilterMax >= msg->message)
                break;
            bMatch = FALSE;
        } while (false);
        if(msg->hwnd){
            WndObj wndObj = WndMgr::fromHwnd(msg->hwnd);
            if(!wndObj || wndObj->bDestroyed)
            {// window destroyed or destroying. don't process the message.
                it = m_msgQueue.erase(it);
                delete msg;
                continue;
            }
        }
        if (bMatch)
            break;
        it++;
    }
   if (it != m_msgQueue.end())
    {
        Msg *msg = (*it);
        if (m_msgPeek && m_bMsgNeedFree)
        {
            delete m_msgPeek;
            m_msgPeek = nullptr;
            m_bMsgNeedFree = false;
        }
        if (msg->message == WM_TIMER && msg->lParam)
        {
            // SetTimer with callback, call it now.
            TIMERPROC proc = (TIMERPROC)msg->lParam;
            m_msgQueue.erase(it);
            //free lock to avoid deadlock.
            LONG lockCount = m_mutex.FreeLock();
            proc(msg->hwnd, WM_TIMER, msg->wParam, msg->time);
            m_mutex.RestoreLock(lockCount);
            delete msg;
            return PeekMessage(pMsg, hWnd, wMsgFilterMin, wMsgFilterMax, wRemoveMsg);
        }
        m_msgPeek = msg;
        if (wRemoveMsg == PM_NOREMOVE)
        { // the peeked message should not be dispatch.
            m_bMsgNeedFree = false;
        }
        else
        {
            m_msgQueue.erase(it);
            m_bMsgNeedFree = true;
        }
        memcpy(pMsg, (MSG *)m_msgPeek, sizeof(MSG));
        return TRUE;
    }

    return FALSE;
}

bool SConnection::getMsg(LPMSG lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax) {
    bool bRet = FALSE;
    for (; !bRet && !m_bQuit;)
    {
        bRet = peekMsg(lpMsg, hWnd, wMsgFilterMin, wMsgFilterMax, PM_REMOVE);
        if (!bRet)
        {
            waitMsg();
        }else if (lpMsg->message == WM_QUIT)
        {
            bRet = FALSE;
            break;
        }
    }

    return bRet;
}

void SConnection::postMsg(HWND hWnd, UINT message, WPARAM wp, LPARAM lp) {
    // Keep MSG::pt on the Win32 screen-coordinate track. Ordinary mouse
    // messages carry client coords in lParam; wheel events already carry
    // screen coords. A later window move shifts only lParam.
    // Compute before m_mutex: ClientToScreen takes the window lock, while
    // PostMessageA holds that window lock before calling postMsg (ABBA if
    // m_mutex were taken first).
    POINT pt = ComputePostedMsgPt(message, hWnd, lp);
    std::unique_lock<CountMutex> lock(m_mutex);
    Msg *pMsg = new Msg;
    pMsg->hwnd = hWnd;
    pMsg->message = message;
    pMsg->wParam = wp;
    pMsg->lParam = lp;
    pMsg->pt = pt;
    m_msgQueue.push_back(pMsg);
    stopEventWaiting();
}

void SConnection::postMsg2(bool bWideChar, HWND hWnd, UINT message, WPARAM wp, LPARAM lp, MsgReply *reply) {
    POINT pt = ComputePostedMsgPt(message, hWnd, lp);
    std::unique_lock<CountMutex> lock(m_mutex);
    if (!bWideChar)
    {
        Msg *pMsg = new Msg(reply);
        pMsg->hwnd = hWnd;
        pMsg->message = message;
        pMsg->wParam = wp;
        pMsg->lParam = lp;
        pMsg->pt = pt;
        postMsg(pMsg);
    }
    else
    {
        MsgW2A *pMsg = new MsgW2A(reply);
        pMsg->orgMsg.message = message;
        pMsg->orgMsg.wParam = wp;
        pMsg->orgMsg.lParam = lp;
        pMsg->hwnd = hWnd;
        pMsg->pt = pt;
        postMsg(pMsg);
    }
}

UINT_PTR SConnection::SetTimer(HWND hWnd, UINT_PTR id, UINT uElapse, TIMERPROC proc) {
    UINT ret = 0;
    std::unique_lock<CountMutex> lock(m_mutex);
    if (hWnd)
    {
        // find exist timer.
        for (auto &it : m_lstTimer)
        {
            if (it.hWnd != hWnd)
                continue;
            if (it.id == id)
            {
                it.fireRemain = uElapse;
                it.proc = proc;
                return id;
            }
        }
        TimerInfo timer;
        timer.id = id;
        timer.fireRemain = uElapse;
        timer.hWnd = hWnd;
        timer.proc = proc;
        timer.elapse = uElapse;
        m_lstTimer.push_back(timer);
        ret = id;
    }
    else
    {
        UINT_PTR newId = 0;
        for (auto &it : m_lstTimer)
        {
            if (it.hWnd)
                continue;
            newId = std::max(it.id, newId);
        }
        TimerInfo timer;
        timer.id = newId + 1;
        timer.fireRemain = uElapse;
        timer.hWnd = 0;
        timer.proc = proc;
        timer.elapse = uElapse;
        m_lstTimer.push_back(timer);
        ret = timer.id;
    }

    if(GetCurrentThreadId() != m_tid){
      dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        stopEventWaiting();
      });
    }else{
        stopEventWaiting();
    }
    return ret;
}

bool SConnection::KillTimer(HWND hWnd, UINT_PTR id) {
    bool bRet = FALSE;
    std::unique_lock<CountMutex> lock(m_mutex);
    for (auto it = m_lstTimer.begin(); it != m_lstTimer.end(); it++)
    {
        if (it->hWnd == hWnd && it->id == id)
        {
            m_lstTimer.erase(it);
            bRet = TRUE;
            break;
        }
    }

    if (bRet)
    {
        // remove timer from message queue.
        auto it = m_msgQueue.begin();
        while (it != m_msgQueue.end())
        {
            auto it2 = it++;
            Msg *msg = *it2;
            if (msg->hwnd == hWnd && msg->message == WM_TIMER && msg->wParam == id)
            {
                m_msgQueue.erase(it2);
                delete msg;
            }
        }
    }
    return bRet;
}

HDC SConnection::GetDC() {
    return m_deskDC;
}

bool SConnection::ReleaseDC(HDC hdc) {
    return TRUE;
}

HWND SConnection::SetCapture(HWND hCapture) {
    HWND hRet = m_hWndCapture;
    if(!setNsWindowCapture(hCapture))
        return hRet;
    m_hWndCapture = hCapture;
    return hRet;
}

bool SConnection::ReleaseCapture() {
    if(!m_hWndCapture)
      return FALSE;
    if(!releaseNsWindowCapture(m_hWndCapture))
        return FALSE;
    m_hWndCapture = NULL;
    return TRUE;
}

HWND SConnection::GetCapture() const {
    return m_hWndCapture;
}

HCURSOR SConnection::SetCursor(HWND hWnd,HCURSOR cursor) {
    if(!hWnd){
        if(!m_msgStack.empty()){
            hWnd = m_msgStack.back()->hwnd;
        }else{
            hWnd = m_hActive;
        }
    }
    if (!hWnd)
        return cursor;
    auto it = m_wndCursor.find(hWnd);
    HCURSOR ret = 0;
    if (it != m_wndCursor.end())
    {
        ret = it->second;
    }
    setNsWindowCursor(hWnd, cursor);
    m_wndCursor[hWnd] = cursor; // update window cursor
    return ret;
}

HCURSOR SConnection::GetCursor() {
    HWND hWnd = GetActiveWnd();
    auto it = m_wndCursor.find(hWnd);
    if (it == m_wndCursor.end())
        return 0;
    return it->second;
}

bool SConnection::DestroyCursor(HCURSOR cursor) {
    for (auto &it : m_wndCursor)
    {
        if (it.second == cursor)
            return FALSE;
    }
    return TRUE;
}

void SConnection::SetTimerBlock(bool bBlock) {
  m_bBlockTimer = bBlock;
}

HWND SConnection::GetActiveWnd() const {
    return m_hActive;
}

bool SConnection::SetActiveWindow(HWND hWnd) {
  return setNsActiveWindow(hWnd);
}

HWND SConnection::WindowFromPoint(POINT pt, HWND hWnd) const {
    return hwndFromPoint(hWnd, pt);
}

bool SConnection::IsWindow(HWND hWnd) const {
    return IsNsWindow(hWnd);
}

void SConnection::shiftQueuedMouseClientPos(HWND hWnd, int dx, int dy) const {
    std::unique_lock<CountMutex> lock(m_mutex);
    ShiftQueuedMouseClientCoords(m_msgQueue, m_msgPeek, m_bMsgNeedFree, hWnd, dx, dy);
}

void SConnection::SetWindowPos(HWND hWnd, int x, int y) const {
    if (!IsWindow(hWnd))
      return;
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
        shiftQueuedMouseClientPos(hWnd, x - wndObj->rc.left, y - wndObj->rc.top);
    setNsWindowPos(hWnd, x, y);
}

void SConnection::SetWindowSize(HWND hWnd, int cx, int cy) const {
    if (!IsWindow(hWnd))
      return;
    setNsWindowSize(hWnd, cx, cy);
}

bool SConnection::MoveWindow(HWND hWnd, int x, int y, int cx, int cy) const {
    if (!IsWindow(hWnd))
      return FALSE;
    SetWindowPos(hWnd, x, y);
    SetWindowSize(hWnd, cx, cy);
    return TRUE;
}

bool SConnection::GetCursorPos(LPPOINT ppt) const {
    // 点击菜单栏/托盘图标时，本进程可能还没有收到对应的鼠标事件，
    // getNsCursorPos 查到的位置会停在光标离开窗口时的旧位置。此时优先使用
    // 输入事件本身记录的全局坐标（见 SetCursorPosHint），保证弹出的菜单定位正确。
    {
        std::unique_lock<std::mutex> lock(m_mutexCursorHint);
        if (m_bCursorHint && GetTickCount64() - m_tsCursorHint <= CURSOR_HINT_TIMEOUT)
        {
            *ppt = m_ptCursorHint;
            return true;
        }
    }
    return getNsCursorPos(ppt);
}

void SConnection::SetCursorPosHint(POINT pt) {
    std::unique_lock<std::mutex> lock(m_mutexCursorHint);
    m_ptCursorHint = pt;
    m_bCursorHint = true;
    m_tsCursorHint = GetTickCount64();
}

int SConnection::GetDpi(bool bx) const {
    return getNsDpi(bx);
}

void SConnection::KillWindowTimer(HWND hWnd) {
   std::unique_lock<CountMutex> lock(m_mutex);
    auto it = m_lstTimer.begin();
    while (it != m_lstTimer.end())
    {
        auto cur = it++;
        if (cur->hWnd == hWnd)
        {
            m_lstTimer.erase(cur);
        }
    }
}

HWND SConnection::GetForegroundWindow() {
    HWND hret = m_hForeground;
    if(!IsNsWindow(hret)){
        hret = getNsForegroundWindow();
    }
    return hret;
}

bool SConnection::SetForegroundWindow(HWND hWnd) {
    bool ret =setNsForegroundWindow(hWnd);
    if(ret){
        m_hForeground = hWnd;
    }
    return ret;
}

bool SConnection::BringWindowToTop(HWND hWnd){
    return setNsWindowToTop(hWnd);
}

bool SConnection::SetWindowOpacity(HWND hWnd, BYTE byAlpha) {
    return setNsWindowAlpha(hWnd,byAlpha);
}

bool SConnection::SetWindowRgn(HWND hWnd, HRGN hRgn) {
    if(hRgn){
        DWORD len = GetRegionData(hRgn, 0, nullptr);
        if (!len)
            return FALSE;
        RGNDATA *pData = (RGNDATA *)malloc(len);
        GetRegionData(hRgn, len, pData);
        const LPRECT prc=(LPRECT)pData->Buffer;
        bool ret = setNsWindowRgn(hWnd, prc, pData->rdh.nCount);
        free(pData);
        return ret;
    }else{
        return setNsWindowRgn(hWnd, nullptr, 0);
    }
}

// 过滤出"可选中"的键盘输入源（Apple TIS）。调用方负责 CFRelease 返回的数组。
static CFArrayRef copyKeyboardInputSources()
{
    NSDictionary *properties = @{
        (__bridge NSString *)kTISPropertyInputSourceCategory:
            (__bridge NSString *)kTISCategoryKeyboardInputSource
    };
    CFArrayRef all = TISCreateInputSourceList(
        (__bridge CFDictionaryRef)properties,
        NO
    );
    if (!all)
        return CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    CFMutableArrayRef result = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    const CFIndex n = CFArrayGetCount(all);
    for (CFIndex i = 0; i < n; ++i)
    {
        TISInputSourceRef src = (TISInputSourceRef)CFArrayGetValueAtIndex(all, i);
        CFStringRef cat = (CFStringRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceCategory);
        if (cat && CFStringCompare(cat, kTISCategoryKeyboardInputSource, 0) != kCFCompareEqualTo)
            continue;
        CFBooleanRef selectable = (CFBooleanRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceIsSelectCapable);
        if (selectable != kCFBooleanTrue)
            continue;
        CFArrayAppendValue(result, src);
    }
    CFRelease(all);
    return result;
}

/* macOS 的 HKL 编码：真实输入源 = 列表索引 + SWINX_HKL_BASE（见 ctypes.h）。
 *
 * Windows 上 HKL 是不透明句柄，其值从不与魔法值 HKL_NEXT(1)/HKL_PREV(0) 冲突；
 * macOS 若直接用索引 0,1,2,... 当 HKL，会撞上这两个魔法值
 * （本类曾因此导致 KeyboardLayoutTest.ActivateThenGetRoundTrip 在索引 2 失败）。
 * 统一加偏移即可彻底避开，0 仍留作"尚未与真实输入源同步"的哨兵。 */

// 当前 TIS 键盘输入源在列表中的索引；找不到返回 -1。调用方负责传入的 list。
//
// 注意：不能再用「指针同一性」匹配（CFArrayGetValueAtIndex(list,i) == cur）。
// TISCreateInputSourceList 与 TISCopyCurrentKeyboardInputSource 各自独立创建
// 输入源对象，指针永不相等，导致永远匹配不到而退回列开头（通常是 ABC），
// 进而让激活/还原 HKL 时把真实输入法（如五笔）误切到 ABC。这里改为按
// kTISPropertyInputSourceID 字符串比较。
static long currentKeyboardInputSourceIndex(CFArrayRef list)
{
    TISInputSourceRef cur = TISCopyCurrentKeyboardInputSource();
    if (!cur)
        return -1;
    CFStringRef curID = (CFStringRef)TISGetInputSourceProperty(cur, kTISPropertyInputSourceID);
    const CFIndex n = CFArrayGetCount(list);
    long idx = -1;
    for (CFIndex i = 0; i < n; ++i)
    {
        TISInputSourceRef src = (TISInputSourceRef)CFArrayGetValueAtIndex(list, i);
        CFStringRef srcID = (CFStringRef)TISGetInputSourceProperty(src, kTISPropertyInputSourceID);
        if (curID && srcID &&
            CFStringCompare(curID, srcID, 0) == kCFCompareEqualTo)
        {
            idx = (long)i;
            break;
        }
    }
    CFRelease(cur);
    return idx;
}

HKL SConnection::GetKeyboardLayout(DWORD idThread)
{
    // 惰性初始化：m_hkl == 0 表示尚未与真实输入源同步，映射到当前输入源的索引
    if (!m_hkl)
    {
        CFArrayRef list = copyKeyboardInputSources();
        long idx = currentKeyboardInputSourceIndex(list);
        m_hkl = (HKL)((idx >= 0 ? (DWORD)idx : 0) + SWINX_HKL_BASE);
        CFRelease(list);
    }
    return m_hkl;
}

UINT SConnection::GetKeyboardLayoutList(int nBuff, HKL *lpList)
{
    CFArrayRef list = copyKeyboardInputSources();
    const CFIndex count = CFArrayGetCount(list);
    if (lpList && nBuff > 0)
    {
        const int n = (nBuff < (int)count) ? nBuff : (int)count;
        for (int i = 0; i < n; ++i)
            lpList[i] = (HKL)((DWORD)i + SWINX_HKL_BASE);
    }
    CFRelease(list);
    return (UINT)count;
}

HKL SConnection::ActivateKeyboardLayout(HKL hKl)
{
    HKL prev = m_hkl;
    if (!m_hkl)
        GetKeyboardLayout(0); // 先与真实输入源同步，保证 group 解码有效
    CFArrayRef list = copyKeyboardInputSources();
    const CFIndex count = CFArrayGetCount(list);
    if (count <= 0)
    {
        CFRelease(list);
        return prev;
    }
    unsigned c = (unsigned)count;
    unsigned group = (unsigned)((DWORD)m_hkl - SWINX_HKL_BASE);
    // Win32 魔法值 HKL_NEXT(1) / HKL_PREV(0) 做循环切换，其余按句柄解码索引
    if (hKl == (HKL)HKL_NEXT)
        group = (group + 1) % c;
    else if (hKl == (HKL)HKL_PREV)
        group = (group + c - 1) % c;
    else
    {
        const DWORD idx = (DWORD)hKl;
        // 非法句柄（含未加偏移的裸索引）不改变当前 layout
        if (idx >= SWINX_HKL_BASE && (idx - SWINX_HKL_BASE) < c)
            group = (unsigned)(idx - SWINX_HKL_BASE);
    }
    TISInputSourceRef src = (TISInputSourceRef)CFArrayGetValueAtIndex(list, group);
    if (src)
        TISSelectInputSource(src);
    CFRelease(list);
    m_hkl = (HKL)((DWORD)group + SWINX_HKL_BASE);
    return prev;
}

HBITMAP SConnection::GetDesktopBitmap() {
    return m_deskBmp;
}

HWND SConnection::GetFocus() const {
    return m_hFocus;
}

bool SConnection::SetFocus(HWND hWnd) {
    if(hWnd==m_hFocus)
        return TRUE;
    if(hWnd){
        setNsFocusWindow(hWnd);
    }
    HWND hOldFocus = m_hFocus;  
    if(hOldFocus){
        SendMessage(hOldFocus,WM_KILLFOCUS,(WPARAM)hWnd,0);
    }
    if(hWnd){
        SendMessage(hWnd,WM_SETFOCUS,(WPARAM)hOldFocus,0);
    }
    m_hFocus = hWnd;
    SLOG_STMI()  << "setFocus hWnd=" << hWnd<<" hOldFocus=" << hOldFocus;
    return TRUE;
}

bool SConnection::IsDropTarget(HWND hWnd) {
    return isNsDropTarget(hWnd);
}

bool SConnection::FlashWindowEx(PFLASHWINFO info) {
    return flashNsWindow(info->hwnd, info->dwFlags,info->uCount,info->dwTimeout);
}

int SConnection::OnGetClassName(HWND hWnd, LPSTR lpClassName, int nMaxCount) {
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return GetAtomNameA(wndObj->clsAtom, lpClassName, nMaxCount);
    }
    return 0;
}

bool SConnection::OnSetWindowText(HWND hWnd, _Window *wndObj, LPCSTR lpszString) {
    wndObj->title = lpszString ? lpszString : "";
    return TRUE;
}

int SConnection::OnGetWindowTextLengthA(HWND hWnd) {
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return wndObj->title.length();
    }
    return 0;
}

int SConnection::OnGetWindowTextLengthW(HWND hWnd) {
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return MultiByteToWideChar(CP_UTF8, 0, wndObj->title.c_str(), wndObj->title.length(), nullptr, 0);
    }
    return 0;
}

int SConnection::OnGetWindowTextA(HWND hWnd, char *buf, int bufLen) {
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        if (bufLen < wndObj->title.length())
        {
            SetLastError(ERROR_INSUFFICIENT_BUFFER);
            return 0;
        }
        strcpy(buf, wndObj->title.c_str());
        return wndObj->title.length();
    }
    return 0;
}

int SConnection::OnGetWindowTextW(HWND hWnd, wchar_t *buf, int bufLen) {
    WndObj wndObj = WndMgr::fromHwnd(hWnd);
    if (wndObj)
    {
        return MultiByteToWideChar(CP_UTF8, 0, wndObj->title.c_str(), wndObj->title.length(), buf, bufLen);
    }
    return 0;
}

HWND SConnection::OnFindWindowEx(HWND hParent, HWND hChildAfter, LPCSTR lpClassName, LPCSTR lpWindowName) {
    // Searched over the window registry rather than [NSApp windows]: a window
    // only gets an NSWindow host once it is shown, while the Win32 API (and its
    // callers, e.g. WebKit's message-only "TimerWindowClass" window) expects
    // FindWindow to see every window that exists.  The AppKit view tree would
    // therefore miss exactly the hidden windows this API is used for.
    (void)hChildAfter; // FindWindow() always passes 0; no resume-after support.
    char szTstCls[1000] = { 0 };
    if (lpClassName && IS_INTRESOURCE(lpClassName)) {
        GetAtomNameA((int)(intptr_t)lpClassName, szTstCls, 1000);
        lpClassName = szTstCls;
    }
    HWND hRet = 0;
    WndMgr::enumerate([&](HWND hWnd, _Window *pWnd) {
        if (hRet || !pWnd)
            return;
        if (hParent) {
            if (pWnd->parent != hParent)
                return;
        } else if (pWnd->dwStyle & WS_CHILD) {
            return; // hParent == 0 searches top-level windows only
        }
        if (lpClassName) {
            char szCls[1000] = { 0 };
            if (!GetAtomNameA(pWnd->clsAtom, szCls, 1000) || strcmp(szCls, lpClassName) != 0)
                return;
        }
        if (lpWindowName && strcmp(pWnd->title.c_str(), lpWindowName) != 0)
            return;
        hRet = hWnd;
    });
    return hRet;
}

extern HWND getHwndFromView(NSView *view);
bool SConnection::OnEnumWindows(HWND hParent, HWND hChildAfter, WNDENUMPROC lpEnumFunc, LPARAM lParam) {
    @autoreleasepool {
        if(!hParent){
            //enum all top level windows
            auto windows = [NSApp windows];
            for (NSWindow *window in windows) {
                HWND hWnd = getHwndFromView(window.contentView);
                if(!hWnd)
                    continue;
                if(!lpEnumFunc(hWnd, lParam))
                    break;
            }
            return TRUE;
        }else{
            NSView * nsParent = (__bridge NSView *)(void*)hParent;
            auto windows = [nsParent subviews];
            for (NSView *view in windows) {
                HWND hWnd = getHwndFromView(view);
                if(!hWnd)
                    continue;
                if(!lpEnumFunc(hWnd, lParam))
                    break;
            }
            return TRUE;
        }
    }
}

HWND SConnection::_GetRoot(HWND hWnd){
    HWND hRoot = hWnd;
    HWND hParent = _GetParent(hWnd);
    while(hParent){
        hRoot  = hParent;
        hParent = _GetParent(hParent);
    }
    return hRoot;
}

HWND SConnection::_GetParent(HWND hWnd){
  WndObj wndObj = WndMgr::fromHwnd(hWnd);
  if(!wndObj)
    return NULL;
  if(wndObj->dwStyle & WS_CHILD)
    return wndObj->parent;
  return NULL;
}

HWND SConnection::OnGetAncestor(HWND hwnd, UINT gaFlags) {
    switch (gaFlags)
    {
    case GA_PARENT:
        return _GetParent(hwnd);
    case GA_ROOT:
        _GetRoot(hwnd);
    case GA_ROOTOWNER:
    {
        HWND ret = _GetRoot(hwnd);
        HWND hOwner = GetParent(ret);
        if (hOwner)
            ret = hOwner;
        return ret;
    }
    default:
        return 0;
    }
}

// ---------------- 多显示器支持 ----------------
// swinx 全局坐标（SOUI 使用物理像素）：主显示器左上角为原点、y 向下、
// 单位为物理像素（与窗口矩形 m_rcPos、鼠标事件客户点同一约定，Retina 下
// 均为 backingScaleFactor 倍的 Cocoa point）。
// Cocoa 全局坐标：主显示器左下角为原点、y 向上、单位为 point。
// 对位于屏 S（scale=k）上的 Cocoa 全局点 (gx,gy)：
//     swinxX = gx * k;  swinxY = (H1 - gy) * k
// 其中 H1 为主屏高度（point）。单屏时退化为旧的"所在屏翻转+乘 scale"。
// 屏 S 自身的 swinx 像素矩形：[ox*k, (ox+w)*k] x [(H1-oy-h)*k, (H1-oy)*k]。

// 主显示器 = Cocoa 全局坐标原点 (0,0) 所在屏；异常时回退 screens[0]
static NSScreen *monPrimaryScreen()
{
    NSArray<NSScreen *> *screens = [NSScreen screens];
    for (NSScreen *s in screens)
    {
        NSRect f = [s frame];
        if (f.origin.x == 0 && f.origin.y == 0)
            return s;
    }
    return [screens count] ? [screens objectAtIndex:0] : nil;
}

static CGFloat monPrimaryHeight()
{
    NSScreen *primary = monPrimaryScreen();
    return primary ? [primary frame].size.height : 0;
}

// 校验 HMONITOR（NSScreen*）仍在当前屏幕列表中，防止显示器拔出后的悬垂句柄
static NSScreen *monValidate(HMONITOR hMonitor)
{
    NSScreen *screen = (__bridge NSScreen *)hMonitor;
    if (!screen)
        return nil;
    for (NSScreen *s in [NSScreen screens])
    {
        if (s == screen)
            return s;
    }
    return nil;
}

// Cocoa 全局矩形（point）-> swinx 全局矩形（物理像素，y 翻转+乘 scale）
static void monCocoaRectToWin(const NSRect &f, CGFloat h1, CGFloat scale, RECT *prc)
{
    prc->left = (int)(f.origin.x * scale);
    prc->right = (int)((f.origin.x + f.size.width) * scale);
    prc->top = (int)((h1 - (f.origin.y + f.size.height)) * scale);
    prc->bottom = (int)((h1 - f.origin.y) * scale);
}

// swinx 像素矩形包含点（Win32 半开区间 [left,right) x [top,bottom)）
static bool monWinRectContainsPt(const RECT &rc, const POINT &pt)
{
    return pt.x >= rc.left && pt.x < rc.right && pt.y >= rc.top && pt.y < rc.bottom;
}

// 点到 swinx 矩形的距离平方；点在矩形内为 0
static double monDistSqToWinRect(const RECT &rc, int x, int y)
{
    double dx = 0, dy = 0;
    if (x < rc.left)
        dx = rc.left - x;
    else if (x >= rc.right)
        dx = x - rc.right + 1;
    if (y < rc.top)
        dy = rc.top - y;
    else if (y >= rc.bottom)
        dy = y - rc.bottom + 1;
    return dx * dx + dy * dy;
}

// 取屏 S 的 swinx 像素矩形
static void monScreenWinRect(NSScreen *s, CGFloat h1, RECT *prc)
{
    monCocoaRectToWin([s frame], h1, [s backingScaleFactor], prc);
}

static NSScreen *monNearestScreenToWinPoint(POINT pt)
{
    CGFloat h1 = monPrimaryHeight();
    NSScreen *best = nil;
    double distMin = -1;
    for (NSScreen *s in [NSScreen screens])
    {
        RECT rc;
        monScreenWinRect(s, h1, &rc);
        double dist = monDistSqToWinRect(rc, pt.x, pt.y);
        if (distMin < 0 || dist < distMin)
        {
            distMin = dist;
            best = s;
        }
    }
    return best;
}

static NSScreen *monNearestScreenToWinRect(const RECT &rc)
{
    POINT center = {(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
    return monNearestScreenToWinPoint(center);
}

// MonitorFrom* 未命中时的标志语义公共尾部
static HMONITOR monHitResult(NSScreen *hit, DWORD dwFlags)
{
    if (hit)
        return (__bridge HMONITOR)hit;
    if (dwFlags == MONITOR_DEFAULTTONULL)
        return NULL;
    return (__bridge HMONITOR)monPrimaryScreen(); // TOPRIMARY / TONEAREST 的桌面外回退
}

int SConnection::GetMonitorCount() const {
    @autoreleasepool {
        return (int)[[NSScreen screens] count];
    }
}

HMONITOR SConnection::GetMonitor(int index) const {
    @autoreleasepool {
        NSArray<NSScreen *> *screens = [NSScreen screens];
        if (index < 0 || index >= (int)[screens count])
            return NULL;
        return (__bridge HMONITOR)[screens objectAtIndex:index];
    }
}

HMONITOR SConnection::GetPrimaryMonitor() const {
    @autoreleasepool {
        NSScreen *primary = monPrimaryScreen();
        return primary ? (__bridge HMONITOR)primary : NULL;
    }
}

bool SConnection::IsPrimaryMonitor(HMONITOR hMonitor) const {
    @autoreleasepool {
        return monValidate(hMonitor) == monPrimaryScreen();
    }
}

bool SConnection::GetMonitorRect(HMONITOR hMonitor, RECT *prc) const {
    @autoreleasepool {
        NSScreen *screen = monValidate(hMonitor);
        if (!screen || !prc)
            return false;
        monScreenWinRect(screen, monPrimaryHeight(), prc);
        return true;
    }
}

bool SConnection::GetMonitorWorkRect(HMONITOR hMonitor, RECT *prc) const {
    @autoreleasepool {
        NSScreen *screen = monValidate(hMonitor);
        if (!screen || !prc)
            return false;
        // visibleFrame 已扣除菜单栏/Dock，即该显示器的工作区
        monCocoaRectToWin([screen visibleFrame], monPrimaryHeight(), [screen backingScaleFactor], prc);
        return true;
    }
}

HMONITOR SConnection::MonitorFromWindow(HWND hWnd, DWORD dwFlags) const {
@autoreleasepool {
        if (!hWnd)
            return dwFlags == MONITOR_DEFAULTTONULL ? NULL : (__bridge HMONITOR)monPrimaryScreen();
        NSWindow *host = getNsHostWindow(hWnd);
        if (!host)
            return dwFlags == MONITOR_DEFAULTTONULL ? NULL : (__bridge HMONITOR)monPrimaryScreen();
        // 窗口 frame 为 Cocoa point，按其所在屏的 scale 换算为 swinx 像素矩形
        NSScreen *screen = [host screen] ?: [NSScreen mainScreen];
        RECT rcWnd;
        monCocoaRectToWin([host frame], monPrimaryHeight(), [screen backingScaleFactor], &rcWnd);
        return MonitorFromRect(&rcWnd, dwFlags);
    }
}

HMONITOR SConnection::MonitorFromPoint(POINT pt, DWORD dwFlags) const {
@autoreleasepool {
        CGFloat h1 = monPrimaryHeight();
        NSScreen *hit = nil;
        // Win32 显示器矩形是半开区间 [left,right) x [top,bottom)：主屏左上角
        // (0,0) 必须命中主屏。全部在 swinx 物理像素空间判定。
        for (NSScreen *s in [NSScreen screens]) {
            RECT rc;
            monScreenWinRect(s, h1, &rc);
            if (monWinRectContainsPt(rc, pt)) {
                hit = s;
                break;
            }
        }
        if (!hit && dwFlags == MONITOR_DEFAULTTONEAREST)
            hit = monNearestScreenToWinPoint(pt);
        return monHitResult(hit, dwFlags);
    }
}

HMONITOR SConnection::MonitorFromRect(LPCRECT lprc, DWORD dwFlags) const {
    @autoreleasepool {
        if (!lprc)
            return GetPrimaryMonitor();
        CGFloat h1 = monPrimaryHeight();
        NSScreen *hit = nil;
        double areaMax = 0;
        // 在 swinx 物理像素空间求与各屏矩形的相交面积（混合 DPI 下逐屏换算）
        for (NSScreen *s in [NSScreen screens]) {
            RECT rcScreen;
            monScreenWinRect(s, h1, &rcScreen);
            long w = std::min(lprc->right, rcScreen.right) - std::max(lprc->left, rcScreen.left);
            long h = std::min(lprc->bottom, rcScreen.bottom) - std::max(lprc->top, rcScreen.top);
            double area = (w > 0 && h > 0) ? (double)w * h : 0.0;
            if (area > areaMax) {
                areaMax = area;
                hit = s;
            }
        }
        if (!hit && dwFlags == MONITOR_DEFAULTTONEAREST)
            hit = monNearestScreenToWinRect(*lprc);
        return monHitResult(hit, dwFlags);
    }
}

int SConnection::GetScreenWidth(HMONITOR hMonitor) const {
    @autoreleasepool {
        NSScreen *screen = (__bridge NSScreen *)hMonitor;
        NSRect rect = [screen frame];
        return rect.size.width * [screen backingScaleFactor];
    }
}

int SConnection::GetScreenHeight(HMONITOR hMonitor) const {
    @autoreleasepool {
        NSScreen *screen = (__bridge NSScreen *)hMonitor;
        NSRect rect = [screen frame];
        return rect.size.height * [screen backingScaleFactor];
    }
}

// Cocoa 没有 X11 root window 那样的原生桌面窗口。Win32 的 GetDesktopWindow()
// 返回覆盖屏幕的可见顶层窗口，调用方（如 SNativeWnd::CenterWindow(
// GetDesktopWindow())）依赖它的矩形按屏幕居中；返回 NULL 会退化成按 owner
// 窗口居中。这里只在 Cocoa 平台层维护一个由 WndMgr 管理的桌面窗口对象：
// 不创建 NSWindow，公共窗口代码与其它平台实现都保持原样。
HWND SConnection::GetScreenWindow() const {
    RECT rc = { 0, 0, 0, 0 };
    HMONITOR mon = GetPrimaryMonitor();
    if (!mon || !GetMonitorRect(mon, &rc)) {
        rc.left = 0;
        rc.top = 0;
        rc.right = GetSystemMetrics(SM_CXSCREEN);
        rc.bottom = GetSystemMetrics(SM_CYSCREEN);
    }
    if (!m_desktopWindow) {
        _Window *wnd = new _Window(0);
        wnd->tid = GetCurrentThreadId();
        wnd->mConnection = const_cast<SConnection *>(this);
        wnd->state = WS_Normal;
        wnd->dwStyle = WS_POPUP | WS_VISIBLE;
        wnd->dwExStyle = 0;
        wnd->hInstance = NULL;
        wnd->clsAtom = 0;
        wnd->bAutoDblClick = FALSE;
        wnd->winproc = DefWindowProcA;
        wnd->parent = 0;
        wnd->owner = 0;
        wnd->rc = rc;
        HWND hWnd = (HWND)(void *)wnd;
        WndMgr::insertWindow(hWnd, wnd);
        m_desktopWindow = wnd;
    } else {
        // 主屏分辨率或排列变化后同步桌面矩形
        m_desktopWindow->rc = rc;
    }
    return (HWND)(void *)m_desktopWindow;
}

void SConnection::UpdateWindowIcon(HWND hWnd, _Window *wndObj) {
   if(wndObj->iconSmall){
    setNsWindowIcon(hWnd,wndObj->iconSmall,FALSE);
   }
   if(wndObj->iconBig){
    setNsWindowIcon(hWnd,wndObj->iconBig,TRUE);
   }
}

uint32_t SConnection::GetVisualID(bool bScreen) const {
    // Empty implementation
    return 0;
}

uint32_t SConnection::GetCmap() const {
    // Empty implementation
    return 0;
}

void SConnection::SetZOrder(HWND hWnd, _Window *wndObj, HWND hWndInsertAfter) {
    // 与 Win32/X11 一致：HWND_TOPMOST/HWND_NOTOPMOST 同步更新窗口扩展样式的
    // WS_EX_TOPMOST 位，宿主 NSWindow 尚未创建时 createNsHostWindow 会据此
    // 设置初始层级。
    if (wndObj) {
        if (hWndInsertAfter == HWND_TOPMOST)
            wndObj->dwExStyle |= WS_EX_TOPMOST;
        else if (hWndInsertAfter == HWND_NOTOPMOST)
            wndObj->dwExStyle &= ~WS_EX_TOPMOST;
    }
    setNsWindowZorder(hWnd, hWndInsertAfter);
}

void SConnection::OnStyleChanged(HWND hWnd,_Window * wndObj,DWORD oldStyle,DWORD newStyle){
    if((oldStyle & WS_DISABLED) != (newStyle & WS_DISABLED)){
        enableNsWindow(hWnd, (newStyle & WS_DISABLED)!=0);
    }
}

void SConnection::OnExStyleChanged(HWND hWnd,_Window * wndObj,DWORD oldStyle,DWORD newStyle){
    if(GetParent(hWnd))
        return;
    if (newStyle & WS_EX_TOPMOST)
    {
        SetZOrder(hWnd, wndObj, HWND_TOPMOST);
    }
    else
    {
        SetZOrder(hWnd, wndObj, HWND_NOTOPMOST); 
    }
    if((oldStyle & WS_EX_TOOLWINDOW) != (newStyle & WS_EX_TOOLWINDOW)){
        setNsWindowToolWindow(hWnd, newStyle & WS_EX_TOOLWINDOW);
    }
}

void SConnection::SendClientMessage(HWND hWnd, uint32_t type, uint32_t *data, int len) {
    // Empty implementation
}

uint32_t SConnection::GetIpcAtom() const {
    // Empty implementation
    return 0;
}

void SConnection::postCallbackTask(CbTask *pTask) {
    std::unique_lock<CountMutex> lock(m_mutex);
    m_lstCallbackTask.push_back(pTask);
    pTask->AddRef();
}

DWORD SConnection::GetWndProcessId(HWND hWnd) {
    CFArrayRef windowInfos = CGWindowListCopyWindowInfo(kCGWindowListOptionIncludingWindow, (CGWindowID)(uintptr_t)hWnd);
    if (windowInfos && CFArrayGetCount(windowInfos) > 0) {
        CFDictionaryRef windowInfo = (CFDictionaryRef)CFArrayGetValueAtIndex(windowInfos, 0);
        CFNumberRef pidRef = (CFNumberRef)CFDictionaryGetValue(windowInfo, kCGWindowOwnerPID);
        
        pid_t pid;
        if (CFNumberGetValue(pidRef, kCFNumberIntType, &pid)) {
            CFRelease(windowInfos);
            return pid;
        }
    }
    
    if (windowInfos) {
        CFRelease(windowInfos);
    }
    
    return -1;
}

HWND SConnection::WindowFromPoint(POINT pt) {
    return hwndFromPoint(NULL,pt);
}

bool SConnection::GetClientRect(HWND hWnd, RECT *pRc) {
    return getNsWindowRect(hWnd, pRc);
}

void SConnection::SendSysCommand(HWND hWnd, int nCmd) {
    sendNsSysCommand(hWnd, nCmd);
}

bool SConnection::IsWindowVisible(HWND hWnd) {
    if (m_desktopWindow && hWnd == (HWND)(void *)m_desktopWindow)
        return true;
    return isNsWindowVisible(hWnd);
}

HWND SConnection::GetWindow(HWND hWnd, _Window *wndObj, UINT uCmd) {
    if (uCmd == GW_OWNER)
    {
        if (!wndObj)
        {
            SetLastError(ERROR_INVALID_HANDLE);
            return 0;
        }
        return wndObj->owner;
    }

  return getNsWindow(hWnd,uCmd);
}

UINT SConnection::RegisterMessage(LPCSTR lpString) {
    return SAtoms::registerAtom(lpString)+WM_USER+100000;
}

bool SConnection::NotifyIcon(DWORD dwMessage, PNOTIFYICONDATAA lpData) {
    return GetTrayIconMgr()->NotifyIcon(dwMessage, lpData);
}

HMONITOR SConnection::GetScreen(DWORD dwFlags) const {
    // 兼容旧接口：GetSystemMetrics 等以 GetScreen(0) 取"当前屏幕"。
    // 多显示器下返回主显示器；dwFlags 暂不参与语义（历史调用均传 0）。
    (void)dwFlags;
    return GetPrimaryMonitor();
}

bool SConnection::CreateCaret(HWND hWnd, HBITMAP hBitmap, int nWidth, int nHeight)
{
    DestroyCaret();
    m_caretInfo.hOwner = hWnd;
    if (hBitmap == (HBITMAP)1) // windows api support hBitmap set to 1 to indicator a gray caret, ignore it.
        hBitmap = nullptr;
    m_caretInfo.hBmp = (HBITMAP)RefGdiObj(hBitmap);
    m_caretInfo.nWidth = nWidth;
    m_caretInfo.nHeight = nHeight;
    m_caretInfo.nVisible = 0;
    return TRUE;
}

bool SConnection::DestroyCaret()
{
    if (m_caretInfo.nVisible > 0)
    {
        KillTimer(m_caretInfo.hOwner, TM_CARET);
    }
    DeleteObject(m_caretInfo.hBmp);
    m_caretInfo.hBmp = NULL;
    m_caretInfo.nHeight = 0;
    m_caretInfo.nWidth = 0;
    m_caretInfo.hOwner = 0;
    m_caretInfo.nVisible = 0;
    return TRUE;
}

bool SConnection::ShowCaret(HWND hWnd)
{
    if (hWnd && hWnd != m_caretInfo.hOwner)
        return FALSE;
    m_caretInfo.nVisible++;
    if (m_caretInfo.nVisible == 1)
    {
        SetTimer(hWnd, TM_CARET, m_caretBlinkTime, NULL);
    }
    return TRUE;
}

bool SConnection::HideCaret(HWND hWnd)
{
    if (hWnd && hWnd != m_caretInfo.hOwner)
        return FALSE;
    m_caretInfo.nVisible--;

    if (m_caretInfo.nVisible == 0)
    {
        KillTimer(hWnd, TM_CARET);
    }
    return TRUE;
}

bool SConnection::SetCaretPos(int X, int Y)
{
    m_caretInfo.x = X;
    m_caretInfo.y = Y;
    return TRUE;
}

bool SConnection::GetCaretPos(LPPOINT lpPoint)
{
    if (!lpPoint)
        return FALSE;
    lpPoint->x = m_caretInfo.x;
    lpPoint->y = m_caretInfo.y;
    return TRUE;
}

const SConnection::CaretInfo* SConnection::GetCaretInfo() const {
    return &m_caretInfo;
}

void SConnection::SetCaretBlinkTime(UINT blinkTime) {
    m_caretBlinkTime = blinkTime;
}

UINT SConnection::GetCaretBlinkTime() const {
    return m_caretBlinkTime;
}

void SConnection::GetWorkArea(HMONITOR hMonitor, RECT* prc) const{
    // 兼容旧接口：按显示器返回工作区（visibleFrame 扣除菜单栏/Dock）
    if (!GetMonitorWorkRect(hMonitor, prc)) {
        if (prc) {
            prc->left = prc->top = 0;
            prc->right = GetScreenWidth(hMonitor);
            prc->bottom = GetScreenHeight(hMonitor);
        }
    }
}

SClipboard* SConnection::getClipboard() {
    return m_clipboard;
}

bool SConnection::EmptyClipboard() {
    bool ret = m_clipboard->emptyClipboard();
    if (ret)
        swinx_notify_clipboard_changed();
    return ret;
}

bool SConnection::IsClipboardFormatAvailable(UINT format) {
    return m_clipboard->hasFormat(format);
}

bool SConnection::OpenClipboard(HWND hWndNewOwner) {
    return m_clipboard->openClipboard(hWndNewOwner);
}

bool SConnection::CloseClipboard() {
    return m_clipboard->closeClipboard();
}

HWND SConnection::GetClipboardOwner() {
    return m_clipboard->getClipboardOwner();
}

HANDLE SConnection::GetClipboardData(UINT uFormat) {
    return m_clipboard->getClipboardData(uFormat);
}


HANDLE SConnection::SetClipboardData(UINT uFormat, HANDLE hMem) {
    HANDLE ret = m_clipboard->setClipboardData(uFormat, hMem);
    if (ret)
        swinx_notify_clipboard_changed();
    return ret;
}

UINT SConnection::RegisterClipboardFormatA(LPCSTR pszName) {
    return SClipboard::RegisterClipboardFormatA(pszName);
}

STrayIconMgr* SConnection::GetTrayIconMgr() {
    return m_trayIconMgr;
}

void SConnection::EnableDragDrop(HWND hWnd, bool enable) {
    setNsDropTarget(hWnd, enable);
}

HRESULT SConnection::DoDragDrop(IDataObject *pDataObject,
                          IDropSource *pDropSource,
                          DWORD dwOKEffect,     
                          DWORD *pdwEffect){
    return doNsDragDrop(pDataObject, pDropSource, dwOKEffect, pdwEffect);
                          }

HWND SConnection::OnWindowCreate(_Window *wnd, CREATESTRUCT *cs, int depth) {
    HWND hWnd = createNsWindow(cs->hwndParent, cs->style, cs->dwExStyle, wnd->bAutoDblClick, cs->lpszName, cs->x, cs->y, cs->cx, cs->cy,this);
    // 每个输入窗口持有一个 HIMC，保存输入法上下文状态（候选窗/组合窗光标跟随等）。
    if (hWnd && !wnd->hIMC)
        wnd->hIMC = ImmCreateContext();
    return hWnd;
}

void SConnection::OnWindowDestroy(HWND hWnd, _Window *wnd) {
    if (wnd->hIMC)
    {
        ImmDestroyContext(wnd->hIMC);
        wnd->hIMC = nullptr;
    }
    closeNsWindow(hWnd);
    if(hWnd == m_hWndCapture)
        m_hWndCapture = 0;
    if(m_hFocus == hWnd)
        m_hFocus = 0;
    if(m_hForeground == hWnd)
        m_hForeground = 0;
    if(m_hActive == hWnd){
        m_hActive = 0;
        HWND hkeyWindow = findNsKeyWindow();
        if(hkeyWindow){
            setNsActiveWindow(hkeyWindow);
        }
    }
}

void SConnection::SetWindowVisible(HWND hWnd, _Window *wndObj, bool bVisible, int nCmdShow) { 
    assert(wndObj);
    if (bVisible)
    {
        if (0 == (wndObj->dwStyle & WS_CHILD))
        { // show a popup window, auto release capture.
            ReleaseCapture();
        }
        showNsWindow(hWnd,SW_SHOW);
        wndObj->dwStyle |= WS_VISIBLE;
        InvalidateRect(hWnd, nullptr, TRUE);
        if (nCmdShow != SW_SHOWNOACTIVATE && nCmdShow != SW_SHOWNA
            && !(GetWindowLongPtrA(hWnd, GWL_EXSTYLE) & WS_EX_NOACTIVATE)
            && !(wndObj->dwStyle & WS_CHILD) && wndObj->mConnection->GetActiveWnd() == 0)
            SetActiveWindow(hWnd);
    }
    else
    {
        showNsWindow(hWnd,SW_HIDE);
        wndObj->dwStyle &= ~WS_VISIBLE;
    }
}

void SConnection::SetParent(HWND hWnd, _Window *wnd, HWND parent) {
    setNsParent(hWnd,parent);
}

void SConnection::SendExposeEvent(HWND hWnd, LPCRECT rc) {
    invalidateNsWindow(hWnd, rc);
}

void SConnection::SetWindowMsgTransparent(HWND hWnd, _Window *wndObj, bool bTransparent) {
    setNsMsgTransparent(hWnd,bTransparent);
}

void SConnection::AssociateHIMC(HWND hWnd, _Window *wndObj, HIMC hIMC) {
    enableNsWindowIme(hWnd,hIMC!=0);
}

void SConnection::flush() {
}

void SConnection::sync() {
}

bool SConnection::IsScreenComposited() const {
    return TRUE;
}

//---------------------------------------------------------
SConnMgr *SConnMgr::instance()
{
    static SConnMgr inst;
    return &inst;
}

SConnection *SConnMgr::getConnection(tid_t tid_, int screenNum)
{
    if (tid_ != 0 && tid_ != m_tid)
    {
        return NULL;
    }
    return m_conn;
}

// 初始化 FontConfig 并添加自定义路径
static bool init_fontconfig_with_custom_dirs(const char** custom_dirs, int dir_count) {
    
    if (!FcInit())
    {
        SLOG_STMW() << "Failed to initialize Fontconfig";
        return FALSE;
    }
    FcConfig *config = FcConfigGetCurrent();
    if (!config)
    {
        SLOG_STMW() << "Failed to get current Fontconfig configuration";
        return FALSE;
    }
    // 添加自定义路径
    for (int i = 0; i < dir_count; i++) {
        if (!FcConfigAppFontAddDir(config, (const FcChar8*)custom_dirs[i])) {
            SLOG_STMW()<<"Warning: Failed to add font directory: "<<custom_dirs[i];
        }
    }
    
    //add  cur dir
    char szCurDir[1024];
    getcwd(szCurDir, sizeof(szCurDir));
    strcat(szCurDir,"/fonts");
    if (!FcConfigAppFontAddDir(config, (const FcChar8*)szCurDir)) {
        SLOG_STMW()<<"Warning: Failed to add font directory: "<<szCurDir;
    }
    return TRUE;
}



class InitFontConfig{
public:
InitFontConfig(){
    const char* mac_font_dirs[] = {
        "/System/Library/Fonts",
        "~/Library/Fonts",
    };
    
    // 初始化 FontConfig
    bool ret = init_fontconfig_with_custom_dirs(mac_font_dirs, ARRAYSIZE(mac_font_dirs));
    if (!ret) {
        SLOG_STMW() << "Failed to initialize FontConfig";
    }
}
};
static InitFontConfig g_initFontConfig;

SConnMgr::SConnMgr()
{
    m_tid = GetCurrentThreadId();
    m_hHeap = HeapCreate(0, 0, 0);
    m_conn = new SConnection(0);
}

SConnMgr::~SConnMgr()
{
    delete m_conn;
    m_conn = NULL;
    CloseHandle(m_hHeap);
}

void SConnection::onTerminate() {
    PostQuitMessage(0);
}

//note, we use postMsg but not sendMsg here. postMsg will fill the msg to msg queue. and stop msg wait right now, which will follow by peekmsg immeadially. therefore, there is no delay for msg handle.
void SConnection::OnNsEvent(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam) {
    postMsg(hWnd, message, wParam, lParam);
}

void SConnection::OnNsActive(HWND hWnd, BOOL bActive) {
    if(!bActive){
        if(m_hFocus){
            if(hWnd == m_hFocus || IsChild(hWnd,m_hFocus))
            {
                SetFocus(0);
            }
        }
    }
    if(bActive)//record last active window
        m_hActive = hWnd;
    SendMessageA(hWnd, WM_ACTIVATE, bActive?1:0, 0);
}

void SConnection::OnDrawRect(HWND hWnd, const RECT &rc, CGContextRef ctx){
  WndObj wndObj = WndMgr::fromHwnd(hWnd);
  if(!wndObj)
    return;
  assert(wndObj->hdc);
  CGContextRef oldCtx = wndObj->hdc->cgCtx;
  BOOL oldOwned = wndObj->hdc->cgCtxOwned;
  wndObj->hdc->cgCtx = ctx;
  wndObj->hdc->cgCtxOwned = NO; // window system 传入的 ctx 非拥有引用，不要 Release
  SetRectRgn(wndObj->invalid.hRgn, rc.left, rc.top, rc.right, rc.bottom);
  SendMessageA(hWnd, WM_PAINT, 0,(LPARAM)wndObj->invalid.hRgn);
  wndObj->hdc->cgCtx = oldCtx;
  wndObj->hdc->cgCtxOwned = oldOwned;
  SetRectRgn(wndObj->invalid.hRgn, 0, 0, 0, 0);
}

void SConnection::updateWindow(HWND hWnd, const RECT &rc){
    updateNsWindow(hWnd,rc);
}

void SConnection::commitCanvas(HWND hWnd, const RECT &rc){
    updateNsWindow(hWnd,rc);
}


void SConnection::BeforeProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (m_msgPeek && m_bMsgNeedFree && m_msgPeek->hwnd == hWnd && m_msgPeek->message == msg && m_msgPeek->wParam == wp && m_msgPeek->lParam == lp)
    {
        m_msgStack.push_back(m_msgPeek);
        m_msgPeek = nullptr;
        m_bMsgNeedFree = false;
    }
}

void SConnection::AfterProcMsg(HWND hWnd, UINT msg, WPARAM wp, LPARAM lp, LRESULT res)
{
    if (m_msgStack.empty() || m_bMsgNeedFree)
        return;
    Msg *lastMsg = m_msgStack.back();

    if (lastMsg->hwnd == hWnd && lastMsg->message == msg && lastMsg->wParam == wp && lastMsg->lParam == lp)
    {
        lastMsg->SetResult(res);
        m_msgStack.pop_back();
        delete lastMsg;
    }
}

void SConnection::EnableWindow(HWND hWnd, int bEnable){
    enableNsWindow(hWnd, bEnable);
}

bool SConnection::IsIconic(HWND hWnd) const{
    return isNsWindowMinimized(hWnd);
}

bool SConnection::IsZoomed(HWND hWnd) const{
    return isNsWindowMaximized(hWnd);
}

int SConnection::ShowCursor(bool bShow){
    if (bShow) {
        m_cursorCount++;
        if (m_cursorCount > 0) {
            [NSCursor unhide];
        }
    } else {
        m_cursorCount--;
        if (m_cursorCount <= 0) {
            m_cursorCount = 0;
            [NSCursor hide];
        }
    }
    return m_cursorCount;
}



struct RawInputDeviceEntry {
    std::string device_path;
    DWORD device_type;
};

static std::map<int, RawInputDeviceEntry> s_rawInputDevices;
static std::recursive_mutex s_rawInputMutex;
static int s_nextDeviceId = 1;

UINT SConnection::GetRawInputDeviceList(
        _Out_writes_opt_(*puiNumDevices) PRAWINPUTDEVICELIST pRawInputDeviceList,
        _Inout_ PUINT puiNumDevices,
        _In_ UINT cbSize)
{
    // TODO: Implement
    return 0;
}

UINT SConnection::GetRawInputDeviceInfoA(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize)
{
    if (!pcbSize)
        return (UINT)-1;

    UINT requiredSize = 0;
    int deviceId = (int)(intptr_t)hDevice;
    std::string device_path;
    DWORD device_type = RIM_TYPEMOUSE;

    {
        std::unique_lock<std::recursive_mutex> lock(s_rawInputMutex);
        auto it = s_rawInputDevices.find(deviceId);
        if (it == s_rawInputDevices.end()) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return (UINT)-1;
        }
        device_path = it->second.device_path;
        device_type = it->second.device_type;
    }

    switch (uiCommand)
    {
        case RIDI_DEVICENAME:
        {
            requiredSize = (UINT)device_path.length() + 1;
            if (pData && *pcbSize >= requiredSize)
                strcpy((char*)pData, device_path.c_str());
            *pcbSize = requiredSize;
            break;
        }
        case RIDI_DEVICEINFO:
        {
            requiredSize = sizeof(RID_DEVICE_INFO);
            if (pData && *pcbSize >= requiredSize)
            {
                RID_DEVICE_INFO* pInfo = (RID_DEVICE_INFO*)pData;
                pInfo->cbSize = sizeof(RID_DEVICE_INFO);
                pInfo->dwType = device_type;
                if (pInfo->dwType == RIM_TYPEMOUSE)
                {
                    pInfo->mouse.dwId = 0;
                    pInfo->mouse.dwNumberOfButtons = 3;
                    pInfo->mouse.dwSampleRate = 125;
                    pInfo->mouse.fHasHorizontalWheel = FALSE;
                }
                else if (pInfo->dwType == RIM_TYPEKEYBOARD)
                {
                    pInfo->keyboard.dwType = 1;
                    pInfo->keyboard.dwSubType = 0;
                    pInfo->keyboard.dwKeyboardMode = 0;
                    pInfo->keyboard.dwNumberOfFunctionKeys = 12;
                    pInfo->keyboard.dwNumberOfIndicators = 3;
                    pInfo->keyboard.dwNumberOfKeysTotal = 104;
                }
                else if (pInfo->dwType == RIM_TYPEHID)
                {
                    pInfo->hid.dwVendorId = 0;
                    pInfo->hid.dwProductId = 0;
                    pInfo->hid.dwVersionNumber = 0;
                    pInfo->hid.usUsagePage = 0;
                    pInfo->hid.usUsage = 0;
                }
            }
            *pcbSize = requiredSize;
            break;
        }
        case RIDI_PREPARSEDDATA:
        {
            requiredSize = 0;
            *pcbSize = requiredSize;
            break;
        }
        default:
            SetLastError(ERROR_INVALID_PARAMETER);
            return (UINT)-1;
    }

    return requiredSize;
}

UINT SConnection::GetRawInputDeviceInfoW(HRAWINPUT hDevice, UINT uiCommand, LPVOID pData, PUINT pcbSize)
{
    if (uiCommand != RIDI_DEVICENAME) {
        return GetRawInputDeviceInfoA(hDevice, uiCommand, pData, pcbSize);
    }
    if (!pcbSize)
        return (UINT)-1;

    UINT requiredSize = 0;
    int deviceId = (int)(intptr_t)hDevice;
    std::string device_path;

    {
        std::unique_lock<std::recursive_mutex> lock(s_rawInputMutex);
        auto it = s_rawInputDevices.find(deviceId);
        if (it == s_rawInputDevices.end()) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return (UINT)-1;
        }
        device_path = it->second.device_path;
    }

    int wLen = MultiByteToWideChar(CP_UTF8, 0, device_path.c_str(), -1, NULL, 0);
    requiredSize = (UINT)(wLen * sizeof(wchar_t));
    if (pData && *pcbSize >= requiredSize)
        MultiByteToWideChar(CP_UTF8, 0, device_path.c_str(), -1, (wchar_t*)pData, wLen);
    *pcbSize = requiredSize;
    return requiredSize;
}
