/*
 * wndplatform.h -- X11 后端专用的窗口私有数据
 *
 * _Window 只按后端选型内嵌一个 WndPlatformData，公共代码（src/wnd.cpp 等）
 * 不再直接持有 visual/cmap 这类只在 X11 有意义的字段。字段由平台层在
 * SConnection::OnWindowCreate / CreateWindowSurface 里填充、在 OnWindowDestroy
 * 里释放。
 *
 */
#ifndef _SWINX_X11_WNDPLATFORM_H_
#define _SWINX_X11_WNDPLATFORM_H_

#include <stdint.h>
#include <xcb/xcb.h>

/* 一个窗口的后备画布（backing store）。
 *
 * 窗口画布的 cairo 表面不再绑在窗口自己的可绘制对象上，而是绑在这块 pixmap
 * 上；一帧结束时 commitCanvas() 用一条 xcb_copy_area 把它搬到窗口。窗口因此
 * 每帧只被一条请求改写，合成器在两条请求之间采样时只看得到「上一帧」或
 * 「这一帧」，看不到画到一半的中间态（ClearRect 之后、背景覆盖之前的那块黑）。
 *
 * pixmap 归 X 服务端持有（窗口像素本来就在那儿），客户端内存零增长、也没有
 * 每帧的客户端拷贝。它天然属于某一个窗口，所以放在窗口的平台数据里，而不是
 * 由 SConnection 集中登记。
 */
struct WndBackingStore
{
    xcb_pixmap_t pixmap = XCB_NONE; // 帧的画布；窗口像素的「真身」。NONE = 没建出来，退回直接画窗口
    xcb_gcontext_t gc = XCB_NONE;   // CopyArea 用；建在窗口上，深度与窗口、pixmap 一致
    int width = 0;
    int height = 0;
    int depth = 0;

    bool valid() const { return pixmap != XCB_NONE && width > 0 && height > 0; }
};

struct WndPlatformData
{
    uint32_t visualId;       /* 本窗创建时选中的 X visual；建 cairo/xcb surface、选 GLX FBConfig 用 */
    uint32_t cmap;           /* 本窗的 X colormap，窗口销毁时释放 */
    WndBackingStore backing; /* 本窗的后备画布，随窗口建立/释放 */
    int minWidth = 0;        /* WM_NORMAL_HINTS 的 PMinSize，取自 WM_GETMINMAXINFO；0 = 未上报 */
    int minHeight = 0;
};

#endif // _SWINX_X11_WNDPLATFORM_H_
