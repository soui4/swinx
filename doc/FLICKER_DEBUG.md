# demo2 刷新黑块闪烁：根因、修复与性能评估

> 记录时间：2026-12-05 定位，2026-12-06 定稿（含性能复测）
> 涉及模块：`demos/demo2`、`swinx`（X11 后端画布 / DC 提交语义 / X 协议错误）
> 目标场景：`translucent="0"` 的宿主窗口，特别是 listview 上移动鼠标、拖动 slider / 滚动条的局部重绘
> 环境：GNOME Shell / Mutter 42.9；demo2 是 X11 客户端（本机走 XWayland）

## 0. 结论

1. **根因不是 flush 次数，也不是 `ClearRect` 画了黑色，而是"一帧不是原子呈现"。**
   X11 上窗口没有自带后备存储：一帧的几百条绘制请求由 X server 逐条执行，合成器按
   vsync 采样窗口像素，采到两条请求之间就会显示"清了屏、控件还没画"的半成品。
2. **修复放在 X11 后端的画布层**：每个窗口配一块服务端 pixmap（`WndPlatformData::backing`），
   帧画进 pixmap，帧结束用**一条** `xcb_copy_area` 搬到窗口。可见窗口每帧只被一个请求改写，
   中间态在物理上无法被采样到。客户端内存零增长（pixmap 在 X server 里），不碰平台无关代码。
3. **性能没有损失**（本轮 A/B 实测，同一台机器、同一段约 35 s 脚本、各 6 次）：
   每帧客户端 CPU 持平（中位数 ≈1.7 ms），客户端 RSS 持平（106.4 MB）；新增的成本是每帧
   一条服务端 `CopyArea`，实测 36 µs（940×620）/ 106 µs（1920×1200），60 fps 下约
   0.11% / 0.53% 单核。
4. 同时修掉了排查过程中暴露的 **10 条 X 协议错误**（伪句柄当窗口 id、未映射窗口设焦点、
   已销毁窗口查属性），现在是 **0 条**。

---

## 1. 现象

`translucent="0"` 的 demo2 里，任何控件刷新都会出现一次黑色方块闪烁；在 listview 上移动
鼠标时最明显：每次 hover 变化只重绘一个小区域，黑色矩形与新内容交替出现。拖动 slider /
滚动条时更明显 —— 能抓到整行纯黑。

复现条件只有三条：`translucent="0"`、发生局部重绘、肉眼观察或用 ~60 fps 抓窗口内容。

---

## 2. 背景：这条路是怎么画上去的

| 配置 | SOUI 侧 render target | 绘制目标 | 特点 |
| --- | --- | --- | --- |
| `translucent="1"` | `CreateRenderTarget(w, h)` | 离屏位图，再交给 presenter 合成 | 天然双缓冲 |
| `translucent="0"` | `CreateRenderTarget2(hwnd)` | 窗口画布（X11 上由 swinx 提供） | 直接画，没有自带后台缓冲 ← 问题场景 |

关键调用链（`translucent="0"`）：

```
WM_PAINT
  ├─ BeginPaint()                    // swinx: GetDCEx + 按更新区设置裁剪
  │   └─ SHostWnd::_RedrawRegion()
  │       ├─ ClearRect(rcInvalid, 0)  // 脏区清成透明黑
  │       └─ 各控件 OnPaint()
  └─ EndPaint()                       // swinx: ReleaseDC → commitCanvas → 一次上屏
```

修复前 `commitCanvas()` 只是 `xcb_flush()`：请求全落到窗口 drawable 上，一条一改窗口像素。

---

## 3. 根因：一帧不是原子呈现

### 3.1 判据

- `ClearRect(rcInvalid, 0)` 画的黑色，在同一帧后续绘制里**一定会被完全覆盖**；拖完静止后
  抓帧也确认没有黑块残留。
- 但把 `ClearRect` 屏蔽掉，闪烁明显变轻（后来又发现拖动时依旧闪）。

最终帧一样、观感却不同，只剩一个解释：**中间态被显示过**。

### 3.2 抓到了半成品帧

用 XTest 注入真实拖动（`xdotool mousemove` 走 `XWarpPointer`，指针被应用抓取后请求会被丢弃，
前几轮"拖动"其实没发生），同时以 ~60 fps 采窗口内容（采样工具见 §11）：

| 状态（各 3 轮） | 采样帧数 | 最差一轮的纯黑像素数 | 最暗帧平均亮度 |
| --- | --- | --- | --- |
| 直绘窗口（基线） | 144 / 138 / 150 | 400 / 5760 / 400 | 212 / **39** / 212 |
| **服务端 pixmap** | 145 / 137 / 152 | **0 / 0 / 0** | 224 / 224 / 224（= 静止帧） |

### 3.3 为什么"每帧只 flush 一次"救不了

`xcb_flush()` 只决定"这批请求什么时候交给 server"，**不决定"它们什么时候被看到"**：

- 一帧 940×620 的绘制是几十到几百条 X 请求，server 逐条执行，通常要几毫秒；
- 合成器按 vsync 采样窗口像素；
- 采样点落在这一批请求中间，看到的就是半成品。

排查过程中还验过两条支路，都**不是**本问题的原因，一并记录以免再走：

| 支路 | 结论 |
| --- | --- |
| `SendExposeEvent()` 里的 `xcb_flush()` 提前送出半帧 | 真实存在，已去掉（见 §5），但去掉后仍闪 |
| cairo 把"不透明窗口上的透明清除"优化成 `PictOpClear`（填黑） | 只让中间态更显眼；在 cairo 合成入口加补丁后 `op=0` 归零，仍闪，补丁已回退 |

结论：要原子呈现，必须让**一帧只有一个请求改动窗口像素**。一条请求只能表达一个操作 ——
`CopyArea` / `PutImage` / `PresentPixmap`，所以帧必须先合成到别处再整体搬过去。

---

## 4. 修复：X11 后端的服务端后备存储

### 4.1 为什么是"服务端"，不是客户端离屏

| 位置 | 谁付内存 | 每帧拷贝 | 影响范围 | 结论 |
| --- | --- | --- | --- | --- |
| 客户端离屏画布 + presenter `BitBlt` | 客户端 +2.3 MB | 客户端全帧拷贝 | 改 `shostwnd.cpp` → **所有平台** | 否 |
| **服务端 pixmap + `CopyArea`** | **X server** | **服务端一次 blit** | **仅 X11 后端** | **采用** |

X11 的窗口本来就没有独立后备存储，"画上去就是最终像素"。给它配一块同尺寸、同 visual 深度的
pixmap，等于把"最终像素"挪到一块不可见的 drawable 上 —— 客户端内存零增长、没有客户端拷贝，
而且天然只影响这个后端。Qt 的 `QXcbBackingStore`（XcbPixmap 模式）是同一思路。

### 4.2 结构：后备画布是窗口自己的平台数据

```cpp
// swinx/src/platform/x11/wndplatform.h
struct WndBackingStore {
    xcb_pixmap_t    pixmap;
    xcb_gcontext_t  gc;          // 建在窗口上：深度与窗口/pixmap 一致，缩放时不必重建
    int width, height, depth;
    bool valid() const { return pixmap != XCB_NONE; }
};
struct WndPlatformData {
    uint32_t        visualId;
    uint32_t        cmap;
    WndBackingStore backing;     // ← 后备画布跟着窗口走
};
```

不进 `SConnection` 的登记表，也不需要 `owner` 指针 / cairo user data 反查：窗口句柄本来就
传进了 `commitCanvas()` / `ResizeSurface()`。生命周期自然跟着窗口：创建、缩放、销毁各一处。

### 4.3 三个阶段

**创建**（`CreateWindowSurface()`）：cairo surface 不再绑窗口 drawable，绑 pixmap。

```cpp
bs.depth  = _depthOfVisual(screen, plat.visualId);   // CopyArea 要求同深度
bs.pixmap = xcb_generate_id(connection);
xcb_create_pixmap(connection, bs.depth, bs.pixmap, win, wid, hei);
bs.gc     = xcb_generate_id(connection);
xcb_create_gc(connection, bs.gc, win, 0, NULL);
surf = cairo_xcb_surface_create(connection, bs.pixmap, visual, wid, hei);
```

建不出来（服务端拒绝 / 内存不足）就退回"直接画窗口"的老路：只是没有单次提交保证，
不会画不出来。

**提交**（`commitCanvas()`，只由最外层 `ReleaseDC` 调用）：

```cpp
cairo_surface_flush(surface);            // deferred_clear / fallback image 先落地
xcb_copy_area(connection, bs.pixmap, win, bs.gc, ...);   // 唯一一个改动窗口像素的请求
flush();
```

**为什么整窗搬**：`rc` 来自 `GetClipBox()`，而 `ReleaseDCInternal()` 在取它之前已经
`RestoreDC(-1)` 把裁剪还原成整窗，所以它几乎总是整窗大小。试过改成"只搬窗口更新区"，
一次 hover 只需 600×56，拷贝量降 85% —— **没有采用**：本帧画进 pixmap 的范围并不保证落在
更新区里（带 `cache` 的控件贴整块缓存图、`WM_NCPAINT` 画客户区外的边框、控件 hot 态整块重画），
漏掉的像素会让屏幕停在旧画面上，直到下一次覆盖到它的重绘。整窗搬是唯一"拷贝区域 ⊇ 本帧所有
绘制"的选择，代价只有一行 `CopyArea`（§7 实测 36 µs）。

**缩放**（`ResizeSurface()`）：先 `cairo_surface_flush()`（`set_drawable` 会丢弃挂起的绘制），
再建新 pixmap、`xcb_copy_area` 把重叠部分搬过去、`cairo_xcb_surface_set_drawable()` 让同一个
surface 指向新 pixmap、释放旧 pixmap。缩放时没被重画的区域因此保持原样，不会闪黑。

**销毁**（`OnWindowDestroy()`）：顺序是 DeleteDC → `DeleteObject(bmp)` → `xcb_free_gc` →
`xcb_free_pixmap`。反过来（先释放 pixmap）cairo 销毁表面时会对着已释放的绘制对象发请求。
`~_Window` 里 `assert(plat.backing.pixmap == 0)` 兜住"窗口没走 OnWindowDestroy"。

### 4.4 验证"每帧一次提交"

`LD_PRELOAD` 拦截 libxcb，按 `xcb_render_create_picture` 记录 picture→drawable 绑定，
于是每条 RENDER 操作都能归属到目标 drawable；同时统计 `xcb_copy_area`：

| 指标（同一段拖拽：slider 往返 + 滚动条） | 直绘（基线） | 服务端 pixmap |
| --- | --- | --- |
| RENDER 操作打**窗口** drawable | **524** | **0** |
| RENDER 操作打 pixmap | 0 | 604（全部） |
| 无法归属的 RENDER 操作 | 0 | 0 |
| `copy_area` 到窗口 | 0 | **35**（= 35 次提交，一帧一条） |

即：窗口每帧只被一条 `CopyArea` 改写，合成器只有"上一帧"和"这一帧"两个可见状态。

---

## 5. 连带修正：提交语义

这两处不是消除闪烁的必要条件，但让"一帧一次提交"的语义干净，保留：

- `sdc.cpp` / `sdc.h`：`nDeferCommit` 是纯粹的 `GetDC`/`ReleaseDC` 配对计数，**不进**
  `DCState`（进了会被 `RestoreDC` 抵消，计数漂到负数，一帧提交多次）。
- `wnd.cpp`：只有计数归零且 `nSave == 0` 的那次 `ReleaseDC` 调 `commitCanvas()`；
  `WM_PAINT` 的 erase 阶段用 `ReleaseDCInternal(..., FALSE)` 配对但不提交。
- `SConnection::SendExposeEvent()` 不再 `xcb_flush()`：所有请求在 `commitCanvas()` 一次送出。
  消息循环本来就有 `SetTimer(TM_DELAY)` / `m_evtSync` 唤醒，不依赖这次 flush。

---

## 6. 顺带修掉的 10 条 X 协议错误

排查时挂的错误事件 hook（拦 `xcb_poll_for_event` / `xcb_wait_for_event`，打印
`response_type == 0`）暴露了 10 条错误。它们不是渲染问题，但每一条都是"向 X 发了不该发的请求"。
用"请求 sequence / 目标窗口 + 调用栈"与错误事件的 sequence 对齐后，是三个独立根因：

| 错误 | 触发点 | 根因 |
| --- | --- | --- |
| `BadWindow` @ `ConfigureWindow`，bad=`0xfffffffe` | `OnExStyleChanged()` → `SetZOrder(..., HWND_NOTOPMOST)` | `HWND_NOTOPMOST`(-2) 是伪句柄，旧代码只识别 `HWND_TOPMOST`/`HWND_TOP`，其余一律当"兄弟窗口 id"发给 X |
| `BadMatch` @ `SetInputFocus`，bad=主窗口 | 启动 `ShowWindow` → `SetActiveWindow()` | `xcb_map_window` 的请求被窗口管理器接管（substructure redirect），返回时窗口还没真正映射，对未映射窗口设焦点就是 `BadMatch` |
| `BadWindow` @ `GetProperty`，bad=已关闭的模态框（4 条/窗口） | `pushEvent()` 处理 `WM_STATE` / `_NET_WM_STATE` 的 `PropertyNotify` → `IsIconic()` | WM withdraw 窗口时先删这两个属性，事件已入队；处理时窗口已销毁，再查属性就打到死窗口上 |

修法（仍只在 `swinx/src/platform/x11/SConnection.{h,cpp}`）：

1. `SetZOrder()` 按 Win32 语义补全四种伪句柄：`HWND_TOPMOST`→`ABOVE`+置顶；
   `HWND_TOP`→`TOP_IF`；`HWND_BOTTOM`→`BELOW`；`HWND_NOTOPMOST`→`ABOVE`+清置顶。
   只有 `WndMgr::fromHwnd()` 命中的兄弟窗口才走 `SIBLING` 重排，否则退化成 `ABOVE`。
2. `SetActiveWindow()` 先查一次 `map_state`：不是 `VIEWABLE` 就把目标记进
   `m_hWndPendingFocus` 并返回；等 `XCB_MAP_NOTIFY` 到了再补 `XSetInputFocus`
   （`OnWindowDestroy()` 里清掉待处理句柄，避免 id 复用后误激活）。
3. `PropertyNotify(WM_STATE / _NET_WM_STATE)` 只处理仍在 `WndMgr` 里的窗口：
   本进程窗口才会被选中 `PROPERTY_CHANGE`，不在表里说明已经销毁，直接跳过；
   `IsIconic` / `netWmStates` / `pMsg->hwnd` 统一用这个校验过的句柄。

验证：同一套"启动 → 开模态框 → OK → 再开 → Cancel → 拖拽 → 缩放 → 原生菜单 → ARGB 菜单"，
错误 **10 → 0**；`xdotool getwindowfocus` 确认启动后焦点落在主窗口，hook 栈显示补投来自
`MapNotify` 分支。

> 测试手法的坑：`xdotool windowclose` 走 `XDestroyWindow`，等于由**别的客户端**直接拆窗口，
> 本进程既没收到 `WM_CLOSE` 也没跑 `DestroyWindow`，WndMap 里还留着它，随后必然一串
> `BadWindow`（本机 4 条）。判断"关窗有没有 X 错误"必须走真实路径（`WM_DELETE_WINDOW` / Alt+F4）。

---

## 7. 性能评估

### 7.1 方法

同一份代码编出两个 `libswinx.so`，用 `LD_LIBRARY_PATH` 切换，其它一切相同：

- **基线**：直绘窗口（`commitCanvas()` 只 flush，RENDER 直接打窗口）；
- **本轮**：服务端 pixmap + 一条 `CopyArea`。

脚本完全相同（hover 三遍列表、拖 slider、拖滚动条、连点 Add）× 各 6 次，单实例运行。
计数器用 `LD_PRELOAD` 挂在 libxcb 上：`xcb_flush` 处读进程 CPU 时钟，累计每帧
"客户端 CPU"；`xcb_render_composite` / `fill_rectangles` 累计"每帧绘制面积"；
`xcb_copy_area` 记录拷贝矩形。

### 7.2 结果

| 指标 | 直绘（基线） | 服务端 pixmap |
| --- | --- | --- |
| 整段脚本（约 35 s）的客户端 CPU（6 次） | 1.01 / 1.03 / 1.12 / 1.22 / 1.23 / 1.29 s（中位 1.17） | 0.94 / 0.95 / 0.95 / 0.96 / 1.00 / 1.08 s（中位 0.96） |
| 实际绘制帧数（6 次） | 89 – 93 | 92 – 93 |
| 每帧客户端 CPU（hover / 拖拽，中位数） | ≈1.7 ms | ≈1.7 ms |
| 客户端 RSS | 106.4 – 106.5 MB | 106.4 – 106.5 MB |
| 窗口上的 RENDER 请求 | 524 条（全部） | **0** |
| 每次提交的 `CopyArea` | 0 | **1**（940×620 = 2.33 MB） |
| 整段脚本的拷贝总量 | 0 | 253 – 276 MB（≈7 MB/s） |

**每帧客户端 CPU 没有差别；整段 CPU 后备存储版反而低一些**（中位 0.96 s vs 1.17 s）。
这部分差异不在绘制里（每帧绘制量相同），可能来自直绘时窗口 drawable 上的 RENDER 请求要多走
"窗口可见性裁剪 + damage 记录"的服务端路径、客户端随之多等往返；没有进一步拆分。
对结论而言只需要"没有变慢"。

### 7.3 新增的那一条 `CopyArea` 有多贵

用独立客户端测服务端 blit 成本（pixmap→pixmap，同深度；每批 2000 条后强制一次
`GetImage` 把 GPU 管线冲干净，取 4 批最好值）：

| 矩形 | µs/次 | 说明 |
| --- | --- | --- |
| 1×1 | 17.3 | 请求本身的固定开销（每请求一次驱动提交） |
| 940×40（一行） | 17.7 | 基本等于固定开销 |
| 200×24（hover 项） | 18.9 | 同上 |
| **940×620（本 demo）** | **36.3** | 净 blit ≈ 19 µs（2.33 MB） |
| 1920×1200（1080p 全窗） | 105.6 | 净 blit ≈ 88 µs（8.8 MB） |

折算：60 fps 下每帧多 19 µs（940×620）/ 88 µs（1080p）= 单核 **0.11% / 0.53%**。
内存侧客户端零增长，代价是 X server 每个窗口多一块 `w×h×4` 的 pixmap（940×620 = 2.33 MB）。

> 边界说明：这里只能测到 X server 侧的 blit 成本。合成器（Mutter）那一侧的收益是**减少**
> 的 —— 直绘时一帧几十条请求各自产生 damage，合成器可能在一帧内多次重采样；现在一帧只有
> 一次 damage。本环境看不到 XWayland / mutter 的进程，故未量化。

### 7.4 结论

- **客户端 CPU：无损失**（每帧持平；整段略低）。
- **内存：客户端无增长**；服务端每窗口 +2.33 MB。
- **服务端：每帧多一次整窗 blit**，36 µs（940×620），随窗口面积线性增长到 106 µs（1080p）。
- 换来的是"屏幕上的每一帧都是完整帧"，以及每帧一次 damage 而不是几十次。

---

## 8. 正确性验证

| 项目 | 结果 |
| --- | --- |
| 与直绘逐像素对比（9 个稳定态：初始 / hover 后 / slider 后 / scroll 后 / add 后 / 缩放 800×540 / 缩回 940×620 / 模态框 / 关闭后） | **md5 全部相同** |
| 缩放往返（940×620 → 800×540 → 940×620） | 布局重排正常，恢复后与缩放前逐像素相同 |
| 真实拖动中的半成品帧（170×40 采样带，~60 fps） | 直绘 3 轮：纯黑像素 400 / 5760 / 400，最暗帧平均亮度 212 / **39** / 212；后备存储 3 轮：纯黑像素 **全 0**，最暗帧平均亮度 224（= 静止帧） |
| 一帧一条请求（`cctrace`） | 窗口上 RENDER 0 条、`copy_area` 35 条 = 提交 35 次，604 条 RENDER 全在 pixmap 上 |
| X 协议错误（启动 / 两次模态框 / 拖拽 / 缩放 / 原生菜单 / ARGB 菜单） | **0 条**（修复前 10 条） |
| 原生弹出菜单 / 32 位 ARGB 自绘菜单 | 160×172（depth 24）/ 198×303（depth 32）窗口均正常显示，圆角、文字、背景无异常 |
| 模态框生命周期 | 打开 → OK、再打开 → Cancel：进程存活，窗口销毁干净 |
| 资源释放 | pixmap/GC 随 `OnWindowDestroy()` 释放；无 `BadPixmap` / `BadDrawable` / `BadGC` |
| 测试进程数 | 单实例；输入用 XTest 注入，每轮核对滑块数值真实变化 |

> 抓帧判据：拖拽看"帧内纯黑像素数"和"采样带平均亮度"，hover 看"最暗帧亮度"。
> 用"帧间差异"判 hover 会把"高亮移动了多行"误判成闪烁。

---

## 9. 走过的弯路（都已回退，留作记录）

1. **给 `BeginPaint/EndPaint` 加延迟提交标志** → 计数被 `RestoreDC` 抵消、一帧提交 3 次。
   正确做法是纯 `GetDC/ReleaseDC` 配对计数（§5）。
2. **改 cairo：不透明窗口跳过透明 `SOURCE`/`CLEAR`** → 只把"中间态是黑色"换成"中间态是背景色"，
   闪烁依旧。补丁已回退。
3. **屏蔽 `ClearRect`** → 症状变轻（黑色换成背景色），机制没变。这条实验本身是重要线索：
   最终帧一样、观感不同 ⇒ 中间态被显示过。
4. **宿主层离屏画布 + 一次 `BitBlt`**（改 `shostwnd.cpp`）→ 能消除闪烁，但客户端多一块与窗口
   等大的画布、每帧多一次全帧拷贝（+0.8 ms），且改的是**平台无关**代码，所有平台一起变。
   否决。
5. **只搬窗口更新区**（本轮试过）→ 拷贝量降 85%，但"本帧画进 pixmap 的范围"可能大于更新区
   （缓存整块贴图 / NC 绘制 / hot 态重画），漏掉的像素会留在屏幕上。收益只有几十 µs/帧，
   不值得冒这个险（§4.3）。

---

## 10. 经验

1. **"屏蔽某一步后症状减轻"不等于"那一步是根因"**。`ClearRect` 画黑只是让中间态更显眼。
2. **能抓到中间态就说明帧不是原子的**。最终帧一致而观感不同，只能是中间态被显示过 ——
   这是"呈现问题 vs 内容问题"的分水岭。
3. **`flush` 语义 ≠ 呈现语义**。`xcb_flush` 只决定请求何时交给 server；server 逐条执行，
   合成器按 vsync 采样。原子呈现必须让一帧只用一个请求改动窗口像素。
4. **"一次提交"必须有一块不可见画布，但它不必在客户端**。服务端 pixmap 是同一件事的更便宜
   实现：内存由 X server 承担，拷贝变成服务端 blit，且天然只影响这一个后端。
5. **修平台问题就改平台层**。同样的逻辑写进 `shostwnd.cpp` 会让所有平台一起变，写进
   `swinx/src/platform/x11/` 则只有 X11 受影响。
6. **性能判断要用数据，而且要能分开"每帧"和"整段"**。用户担心"多一层 buffer 掉性能"是对的：
   客户端离屏方案实测 +0.8 ms/帧；服务端 pixmap 的每帧客户端 CPU 仍是 1.7 ms（与直绘相同），
   真正"多出来的"是服务端 36 µs 的一次 blit。
7. **拷贝范围宁可大不可小**。present 的矩形必须是"本帧所有绘制"的超集，否则屏幕上会留下
   永远追不上的旧像素；在拿不到精确绘制区域之前，整窗就是那个超集。
8. **UI 自动化先证明输入真的生效**。`xdotool mousemove` 走 `XWarpPointer`，指针被应用抓取后
   请求被丢弃（还伴随 15 s 的 `XSync` 阻塞），看起来拖了、其实没动。改用 XTest 注入，并每次
   核对控件数值。
9. **抓不到屏幕就抓窗口内容**。Wayland 下 `XGetImage(root)` 直接 `BadMatch`，`xwd -id`/
   `XGetImage` 取窗口内容仍可靠；整窗 2.3 MB 一张太慢（约 80 ms），改成取 170×40 的小带子
   才能到 60 fps。
10. **X 错误要用 sequence 归因**。错误事件是异步的，收到时栈已无意义；把请求时的 cookie
    sequence / 目标窗口 + 调用栈打出来，再和错误事件的 sequence 对齐，才指得到真正那一行。
11. **Win32 的伪句柄不能当 X id 用**。`HWND_TOP(0)` / `HWND_BOTTOM(1)` / `HWND_TOPMOST(-1)` /
    `HWND_NOTOPMOST(-2)` 只是枚举语义；漏一个就会把 `0xfffffffe` 当窗口发给 X。
12. **`xcb_map_window` 返回 ≠ 窗口已映射**。有 WM 时 map 请求被 substructure redirect 接管，
    窗口要等 reparent 完才 viewable；紧接着 `XSetInputFocus` 必然 `BadMatch`。正确做法是查
    `map_state`，不可见就挂起，等 `MapNotify` 再补。
13. **事件队列里的窗口可能在处理时已经没了**。WM withdraw 会先删 `WM_STATE`，随后我们才销毁
    窗口；处理属性事件前先用 `WndMgr` 校验窗口还活着。
14. **平台私有资源放进窗口的平台数据**。后备 pixmap、GC 都是"一个窗口一份"，放进
    `WndPlatformData` 后创建/缩放/销毁天然跟着窗口走，不需要登记表、owner 指针，也不需要用
    cairo user data 反查"这块画布属于谁"。

---

## 11. 相关文件

| 文件 | 改动 |
| --- | --- |
| **`swinx/src/platform/x11/wndplatform.h`** | 新增 `WndBackingStore{pixmap, gc, w, h, depth}`，作为 `WndPlatformData::backing` |
| **`swinx/src/platform/x11/SConnection.cpp`** | 根因修复：`CreateWindowSurface()` 建服务端 pixmap + GC；`commitCanvas()` 一帧一条 `xcb_copy_area`（整窗，理由见 §4.3）；`ResizeSurface()` 换 pixmap 并保留重叠内容；`OnWindowDestroy()` 先拆 DC/位图再释放 GC/pixmap。另含第十三轮的 3 处 X 协议错误修复（`SetZOrder` / `SetActiveWindow` / `PropertyNotify`） |
| **`swinx/src/platform/x11/SConnection.h`** | 新增 `m_hWndPendingFocus`（未映射窗口的待激活请求）；`SendExposeEvent()` 不再 flush |
| `swinx/src/wndobj.cpp` | `~_Window` 增加 `assert(plat.backing.pixmap == 0)` |
| `swinx/src/wnd.cpp` | `ReleaseDCInternal(..., bCommit)`；`--nDeferCommit` 提前到 `nSave` 检查之前；erase 阶段不提交 |
| `swinx/src/sdc.h` / `sdc.cpp` | `nDeferCommit` 注释与实现改为纯 `GetDC`/`ReleaseDC` 配对语义，不进 `DCState` |
| `SOUI/src/core/shostwnd.cpp` | 与本次修复无关：`translucent="0"` 仍是 `CreateRenderTarget2(hwnd)`（第十轮的离屏分支已回退，仅留注释） |
| `swinx/thirdparty/cairo/src/cairo-xcb-surface-render.c` | 已恢复原样（第九轮补丁回退，存档 `/tmp/cairo_opaque_skip.patch`） |
| `demos/demo2/uires/xml/dlg_main.xml` | 机制注释，`translucent="0"` |

> `swinx` 是子模块，改动需在子模块内单独提交。

### 复测用的工具（都在 `/tmp/perf`，不随仓库提交）

| 工具 | 用途 |
| --- | --- |
| `flt.so`（`flt.c`） | 挂 `xcb_flush` / `xcb_copy_area` / `xcb_render_*`，输出每帧客户端 CPU、绘制面积、拷贝矩形 |
| `cctrace.so`（`/tmp/cctrace.c`） | 按 picture→drawable 归属 RENDER 操作，统计"打在窗口上"的数量 |
| `grab`（`grab.c`） | 以 ~60 fps 采样窗口的一个小矩形，输出纯黑像素数与平均亮度 |
| `copybench`/`bench2`（`copybench.c`/`bench2.c`） | 服务端 `CopyArea` 成本，按矩形尺寸给 µs |
| `run.py` / `verify.py` / `xerrs.py` | A/B 性能脚本、逐态像素比对、X 错误场景 |
