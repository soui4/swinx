#include <windows.h>
#include <atomic>
#include "uimsg.h"
#include "sfr_config.h" /* SFR_PLATFORM，见 src/wnd.cpp 同名注释 */
#if defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM
#include "SDragdrop.h"
#endif // defined(__linux__) && !defined(__OHOS__) && !SFR_PLATFORM
#include "log.h"
#define kLogTag "uimsg"

MsgPaint::~MsgPaint()
{
    if (rgn)
    {
        DeleteObject(rgn);
    }
}
void IpcMsg::gen_suid(suid_t *uid)
{
    static std::atomic<uint32_t> s_uid_index(0);
    uint32_t *p = (uint32_t *)uid;
    *p++ = getpid();
    *p++ = s_uid_index++;
}

void IpcMsg::suid2string(const suid_t id, char *buf)
{
    for (size_t i = 0; i < sizeof(suid_t); i++)
    {
        sprintf(buf, "%02x", id[i]);
        buf += 2;
    }
    *buf = 0;
}

std::string IpcMsg::get_share_mem_name(const suid_t id)
{
    char buf[25];
    suid2string(id, buf);
    std::string mem_name = "/smsg_";
    mem_name += buf;
    return mem_name;
}

std::string IpcMsg::get_ipc_event_name(const suid_t id)
{
    char buf[25];
    suid2string(id, buf);
    std::string event_name = "/sevt_";
    event_name += buf;
    return event_name;
}

IpcMsg::IpcMsg(HWND hWnd, const uint32_t data[5])
    : shareMem(nullptr)
    , synEvt(INVALID_HANDLE_VALUE)
    , hasResult(false)
{
    hwnd = hWnd;
    message = data[0];
    suid_t id;
    memcpy(id, data + 1, sizeof(id));
    std::string strEvt = get_ipc_event_name(id);
    // SLOG_STMI()<<"handle ipcmsg,event name="<<strEvt.c_str();
    synEvt = CreateEventA(nullptr, FALSE, FALSE, strEvt.c_str());

    std::string strMem = get_share_mem_name(id);
    // SLOG_STMI()<<"handle ipcmsg,share memory name="<<strMem.c_str();
    shareMem = new swinx::SharedMemory;
    shareMem->init(strMem.c_str(), 0); // open exist share mem.
    MsgLayout *msgLayout = (MsgLayout *)shareMem->buffer();
    if (message == WM_COPYDATA)
    {
        wParam = msgLayout->wp;
        cds.dwData = msgLayout->lp;
        LPBYTE extra = (LPBYTE)(msgLayout + 1);
        cds.cbData = *(DWORD *)extra;
        cds.lpData = extra + sizeof(DWORD);
        lParam = (LPARAM)&cds;
        // LOG_STMI("msg")<<"recv copydata msg, dwData="<<cds.dwData<<" cbData="<<cds.cbData;
    }
    else
    {
        wParam = msgLayout->wp;
        lParam = msgLayout->lp;
        // LOG_STMI("msg")<<"recv ipc msg="<<message<<" wp="<<wParam<<" lp="<<lParam;
    }
}

IpcMsg::~IpcMsg()
{
    // LOG_STMI("msg")<<"ipc msg release";
    if (!hasResult)
    {
        SetEvent(synEvt);
    }
    CloseHandle(synEvt);
    delete shareMem;
}

void IpcMsg::SetResult(LRESULT res)
{
    // LOG_STMI("msg")<<"ipc msg SetResult "<<res;
    hasResult = true;
    MsgLayout *msgLayout = (MsgLayout *)shareMem->buffer();
    msgLayout->ret = res;
    SetEvent(synEvt);
}
//-----------------------------------------------------------
#if defined(__linux__) && !defined(__OHOS__) && !defined(__ANDROID__) && !SFR_PLATFORM && !defined(SWINX_USE_WAYLAND)
DragEnterData::DragEnterData(XDndDataObjectProxy *_pData)
{
    pData = _pData;
    if (pData)
        pData->AddRef();
}
DragEnterData::~DragEnterData()
{
    if (pData)
    {
        pData->Release();
        pData = NULL;
    }
}
#endif // defined(__linux__) && !defined(__OHOS__) && !defined(__ANDROID__) && !SFR_PLATFORM


bool IsClientPosMouseMessage(UINT message)
{
    switch (message)
    {
    case WM_MOUSEMOVE:
    case WM_MOUSEHOVER:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
        return true;
    default:
        return false;
    }
}

bool IsMouseMessage(UINT message)
{
    return IsClientPosMouseMessage(message) ||
           message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL ||
           message == WM_MOUSELEAVE;
}

// GetParent() also reports the owner of a top-level window. An owned popup
// does not move with its owner, so only real child chains are followed.
bool IsWindowOrDescendant(HWND hWnd, HWND hAncestor)
{
    if (!hWnd || !hAncestor)
        return false;
    for (HWND h = hWnd; h; )
    {
        if (h == hAncestor)
            return true;
        if (!(GetWindowLongPtrA(h, GWL_STYLE) & WS_CHILD))
            break;
        h = GetParent(h);
    }
    return false;
}

// MSG::pt is the canonical screen coordinate of a mouse message. Recompute the
// client coordinate in lParam from it whenever the target window moves, so an
// application that computes `window + (client - clickClient)` stays equivalent
// to `pointerScreen + grabOffset` and never accumulates drift.
//
// dx/dy are the origin delta of the window that moved; pass 0 when the cached
// window rect is already current (e.g. while converting a raw platform event).
void RecomputeMouseClientCoord(Msg *msg, int dx, int dy)
{
    if (!msg || !IsClientPosMouseMessage(msg->message))
        return;
    RECT rc = {};
    if (!GetWindowRect(msg->hwnd, &rc))
        return;
    msg->lParam = MAKELPARAM(msg->pt.x - (rc.left + dx),
                             msg->pt.y - (rc.top + dy));
}

POINT ComputePostedMsgPt(UINT message, HWND hWnd, LPARAM lp)
{
    POINT pt = { 0, 0 };
    if (IsClientPosMouseMessage(message))
    {
        pt.x = GET_X_LPARAM(lp);
        pt.y = GET_Y_LPARAM(lp);
        if (!hWnd || !ClientToScreen(hWnd, &pt))
            GetCursorPos(&pt);
    }
    else if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL)
    {
        pt.x = GET_X_LPARAM(lp);
        pt.y = GET_Y_LPARAM(lp);
    }
    else if (message == WM_MOUSELEAVE)
    {
        GetCursorPos(&pt);
    }
    return pt;
}

void FillPostedMsgPt(Msg *msg, HWND hWnd)
{
    if (!msg)
        return;
    msg->pt = ComputePostedMsgPt(msg->message, hWnd, msg->lParam);
}

void ShiftQueuedMouseClientCoords(std::list<Msg *> &queue, Msg *peek,
                                         bool peekOwned, HWND hWnd, int dx, int dy)
{
    if (!hWnd)
        return;
    if (queue.empty() && (!peekOwned || !peek))
        return;

    // Only client-coordinate mouse messages need lParam recomputed; skip all
    // other queued messages before touching WndMgr. Consecutive messages
    // usually target the same window, so cache the last window's descendant
    // test and rect: GetWindowRect walks the parent chain under window locks,
    // which made dragging with a long queue costly.
    HWND hCached = NULL;
    bool bIsDesc = false;
    bool bHasRect = false;
    RECT rcCached = { 0, 0, 0, 0 };

    auto shiftOne = [&](Msg *msg) {
        if (!msg || !IsClientPosMouseMessage(msg->message))
            return;
        if (msg->hwnd != hCached)
        {
            hCached = msg->hwnd;
            bIsDesc = IsWindowOrDescendant(msg->hwnd, hWnd);
            bHasRect = false;
            if (bIsDesc)
            {
                rcCached = RECT{ 0, 0, 0, 0 };
                bHasRect = GetWindowRect(msg->hwnd, &rcCached) != FALSE;
            }
        }
        if (!bIsDesc || !bHasRect)
            return;
        msg->lParam = MAKELPARAM(msg->pt.x - (rcCached.left + dx),
                                 msg->pt.y - (rcCached.top + dy));
    };

    for (Msg *msg : queue)
        shiftOne(msg);
    // With PM_NOREMOVE the peeked message is still in the queue; with
    // PM_REMOVE it is owned by the peek slot only.
    if (peek && peekOwned)
        shiftOne(peek);
}
