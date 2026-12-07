/*
 * layeredwindow.cpp -- UpdateLayeredWindow / UpdateLayeredWindowIndirect
 *
 * 分层窗口的逐像素 alpha 合成。实现只用 GDI 公开面（GetDC / BitBlt /
 * AlphaBlend / CreateCompatibleDC），因此对 cairo、CoreGraphics、Canvas2D
 * 三个绘图后端是同一份语义，不放在某个平台目录里各抄一份（见 AGENTS.md
 * 第 2 节「实现下沉」）。
 *
 * 与 Win32 的取舍：
 *   - 只支持 ULW_ALPHA；ULW_COLORKEY / ULW_OPAQUE 显式返回 FALSE，不假装成功。
 *   - 目标窗口画布带 alpha 通道（合成器环境下的 ARGB 窗口）时，源图的
 *     逐像素 alpha 原样保留，交给合成器与桌面叠加；目标是不带 alpha 的
 *     24 位窗口时没有透明度可表达，按 Win32 观感把颜色预乘到黑底（等价于
 *     把 AlphaBlend 的结果贴到黑背景上），这与 SOUI 原来的离屏位图 alpha
 *     处理一致。
 *   - prcDirty 按窗口客户区坐标解释（SOUI 传入的是失效区），只重画该区域。
 *
 * freertos 端口没有分层窗口概念，其 UpdateLayeredWindow 在
 * src/platform/freertos/sysapi.cpp 里恒返回 FALSE，这里的实现不参与编译。
 */
#include <sfr_config.h>
#include <windows.h>
#include <gdi.h>

#if !SFR_PLATFORM

namespace
{

// 返回 TRUE 表示这次请求已经处理（包括空失效区这种「无事可做」）；
// FALSE 表示参数不支持或取窗口 DC 失败，调用方需要走自己的降级路径。
BOOL UpdateLayeredWindowInternal(HWND hWnd, const UPDATELAYEREDWINDOWINFO *pInfo)
{
    if (!hWnd || !pInfo || !pInfo->hdcSrc)
        return FALSE;
    if ((pInfo->dwFlags & ULW_ALPHA) == 0 || (pInfo->dwFlags & ULW_COLORKEY) != 0)
        return FALSE;

    BLENDFUNCTION bf;
    if (pInfo->pblend)
    {
        if (pInfo->pblend->BlendOp != AC_SRC_OVER)
            return FALSE;
        bf = *pInfo->pblend;
    }
    else
    {
        bf.BlendOp = AC_SRC_OVER;
        bf.BlendFlags = 0;
        bf.SourceConstantAlpha = 0xFF;
        bf.AlphaFormat = AC_SRC_ALPHA;
    }
    // Win32：SourceConstantAlpha == 0 表示只用源图的逐像素 alpha。
    BYTE byAlpha = bf.SourceConstantAlpha ? bf.SourceConstantAlpha : 0xFF;

    // Win32 语义允许顺带移动/缩放窗口。SOUI 每次传入的正是当前窗口矩形与
    // 尺寸，只有真正变化时才调用 SetWindowPos，避免影响正常的呈现路径。
    if (pInfo->pptDst || pInfo->psize)
    {
        RECT rc;
        if (!GetWindowRect(hWnd, &rc))
            return FALSE;
        int x = rc.left, y = rc.top;
        int cx = rc.right - rc.left, cy = rc.bottom - rc.top;
        BOOL bChange = FALSE;
        if (pInfo->pptDst && (pInfo->pptDst->x != x || pInfo->pptDst->y != y))
        {
            x = pInfo->pptDst->x;
            y = pInfo->pptDst->y;
            bChange = TRUE;
        }
        if (pInfo->psize && (pInfo->psize->cx != cx || pInfo->psize->cy != cy))
        {
            cx = pInfo->psize->cx;
            cy = pInfo->psize->cy;
            bChange = TRUE;
        }
        if (bChange)
            SetWindowPos(hWnd, NULL, x, y, cx, cy, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    int nWid = pInfo->psize ? pInfo->psize->cx : 0;
    int nHei = pInfo->psize ? pInfo->psize->cy : 0;
    if (nWid <= 0 || nHei <= 0)
    {
        RECT rc;
        if (!GetWindowRect(hWnd, &rc))
            return FALSE;
        nWid = rc.right - rc.left;
        nHei = rc.bottom - rc.top;
    }

    RECT rcDirty = { 0, 0, nWid, nHei };
    if (pInfo->prcDirty)
    {
        rcDirty = *pInfo->prcDirty;
        if (rcDirty.left < 0)
            rcDirty.left = 0;
        if (rcDirty.top < 0)
            rcDirty.top = 0;
        if (rcDirty.right > nWid)
            rcDirty.right = nWid;
        if (rcDirty.bottom > nHei)
            rcDirty.bottom = nHei;
    }
    int nDirtyWid = rcDirty.right - rcDirty.left;
    int nDirtyHei = rcDirty.bottom - rcDirty.top;
    if (nDirtyWid <= 0 || nDirtyHei <= 0)
        return TRUE; // 空失效区：没有需要上屏的像素

    POINT ptSrc = { 0, 0 };
    if (pInfo->pptSrc)
        ptSrc = *pInfo->pptSrc;

    HDC hdc = GetDC(hWnd);
    if (!hdc)
        return FALSE;

    BOOL bRet = FALSE;
    if (byAlpha == 0xFF)
    {
        // 常量 alpha 为满：源图（含逐像素 alpha）直接替换窗口对应区域。
        bRet = BitBlt(hdc, rcDirty.left, rcDirty.top, nDirtyWid, nDirtyHei, pInfo->hdcSrc, ptSrc.x + rcDirty.left, ptSrc.y + rcDirty.top, SRCCOPY);
    }
    else
    {
        // 先把源图乘上常量 alpha 放到一块透明位图上，再原样贴到窗口：
        // 目标画布带 alpha 时得到预乘的 RGBA，交给合成器；不带 alpha 时
        // 预乘后的 RGB 就是压在黑底上的观感。
        HDC hMem = CreateCompatibleDC(hdc);
        HBITMAP hBmp = hMem ? CreateCompatibleBitmap(hdc, nDirtyWid, nDirtyHei) : NULL;
        if (hMem && hBmp)
        {
            HGDIOBJ hOld = SelectObject(hMem, hBmp);
            int nOldRop = SetROP2(hMem, R2_COPYPEN);
            BLENDFUNCTION bfBlend;
            bfBlend.BlendOp = AC_SRC_OVER;
            bfBlend.BlendFlags = 0;
            bfBlend.SourceConstantAlpha = byAlpha;
            bfBlend.AlphaFormat = AC_SRC_ALPHA;
            AlphaBlend(hMem, 0, 0, nDirtyWid, nDirtyHei, pInfo->hdcSrc, ptSrc.x + rcDirty.left, ptSrc.y + rcDirty.top, nDirtyWid, nDirtyHei, bfBlend);
            SetROP2(hMem, nOldRop);
            bRet = BitBlt(hdc, rcDirty.left, rcDirty.top, nDirtyWid, nDirtyHei, hMem, 0, 0, SRCCOPY);
            SelectObject(hMem, hOld);
        }
        if (hBmp)
            DeleteObject(hBmp);
        if (hMem)
            DeleteDC(hMem);
    }
    ReleaseDC(hWnd, hdc);
    return bRet;
}

} // namespace

BOOL WINAPI UpdateLayeredWindow(HWND hWnd, HDC hdcDst, POINT *pptDst, SIZE *psize, HDC hdcSrc, POINT *pptSrc, COLORREF crKey, BLENDFUNCTION *pblend, DWORD dwFlags)
{
    UPDATELAYEREDWINDOWINFO info;
    info.cbSize = sizeof(info);
    info.hdcDst = hdcDst;
    info.pptDst = pptDst;
    info.psize = psize;
    info.hdcSrc = hdcSrc;
    info.pptSrc = pptSrc;
    info.crKey = crKey;
    info.pblend = pblend;
    info.dwFlags = dwFlags;
    info.prcDirty = NULL;
    return UpdateLayeredWindowInternal(hWnd, &info);
}

BOOL WINAPI UpdateLayeredWindowIndirect(HWND hWnd, const UPDATELAYEREDWINDOWINFO *pULWInfo)
{
    return UpdateLayeredWindowInternal(hWnd, pULWInfo);
}

#endif // !SFR_PLATFORM
