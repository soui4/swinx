# Apple 平台 HWND 宿主窗口所有权说明

本文说明 macOS（Cocoa / `NSWindow`）与 iOS（UIKit / `UIWindow`）上 swinx HWND 宿主窗口为什么必须由 swinx 自己持有，旧实现为什么会出现对象释放不完全，以及修复后的不变量。这里讨论的是 **HWND 背后的原生窗口对象生命周期**，不是 SOUI 控件树或 GDI 对象引用计数。

## 1. 共同的 HWND 载体模型

两个平台都把 Win32 的 `HWND` 映射到一个 Objective-C 视图对象：

| 平台 | HWND 载体 | 宿主窗口 |
|---|---|---|
| macOS | `SNsWindow : NSView` | `SNsWindowHost : NSWindow` / `SNsPanelHost : NSPanel` |
| iOS | `SUIView : UIView` | `UIWindow` |

创建视图时，`m_hWnd = (__bridge_retained void *)self` 让 HWND 句柄表持有视图的一份 `+1` 引用；`destroy` 里 `CFBridgingRelease((void*)m_hWnd)` 归还这份引用。因此视图本身有明确的 HWND 所有权。

但根窗口还需要一个原生宿主窗口（macOS 的 `NSWindow`，iOS 的 `UIWindow`）来承载内容视图、参与窗口列表和事件派发。宿主窗口的所有权不能只依赖局部变量或 AppKit/UIKit 的隐含行为，否则视图与宿主窗口的释放顺序会失控。

## 2. macOS 旧版本的问题

旧版 `createNsHostWindow` 用 `[[SNsWindowHost alloc] init...]` 创建宿主窗口，并把它设为内容视图的宿主。ARC 局部变量 `host` 函数返回时就会释放；如果不额外持有，窗口只剩系统侧隐含引用。这个隐含引用既不是 swinx 能显式归还的所有权，也不保证在 `close` 之后按 swinx 的时序结束。

更关键的是，`SNsWindowHost` / `SNsPanelHost` 的 `close` 覆盖实现只做了：

```objc
[self makeFirstResponder:nil];
[self setContentView:nil];
[self setDelegate:nil];
[self orderOut:nil];
[self update];
```

它没有调用 `[super close]`。也就是说，AppKit 定义的“窗口已关闭”语义根本没有执行：窗口列表状态、内部标志与关闭收尾都没有按 `NSWindow close` 的路径完成。于是出现两类风险：

1. 宿主窗口对象没有确定、显式的释放者，关闭后可能残留；
2. 内容视图与宿主窗口的断链顺序依赖 AppKit 隐含行为，`closeNsWindow` 再 `destroy` 视图时可能拿到已经不一致的窗口状态。

需要注意的是，不能简单把 `[super close]` 补回去就结束。`NSWindow` 默认 `releasedWhenClosed = YES`：真正的 `close` 会由 AppKit 再释放一次窗口。ARC 下同一对象还被局部变量 / 属性强持有，补上 `[super close]` 会与这份自释放叠加，表现为关闭窗口（例如 MessageBox）时过度释放、随后崩溃。这正是当前未提交改动里“不调用 super close、自己持有一份 `+1`”这条 workaround 想绕开的问题；但它仍然禁止了 AppKit 的正常收尾，所以没有真正解决残留。

## 3. macOS 修复后的所有权协议

修复把“AppKit 状态收尾”和“对象生命周期”拆成两件独立的事：

### 3.1 关闭 AppKit 自释放

`SNsWindowHost` / `SNsPanelHost` 的 init 中显式设置：

```objc
[self setReleasedWhenClosed:NO];
```

从此 `NSWindow` 不再自己释放对象，`close` 只负责状态清理。`[super close]` 因此可以安全调用，不再与 ARC 的强引用重复释放。

### 3.2 swinx 显式持有宿主窗口

`createNsHostWindow` 创建宿主窗口后调用 `retainHostOwnership`，内部用 `CFBridgingRetain(self)` 取得并保存一份 `+1`。这份引用是宿主窗口在 swinx 侧的唯一显式所有权，保证 ARC 局部变量返回后窗口仍然存活。

### 3.3 固定的销毁顺序

`closeNsWindow` 按以下顺序执行：

1. 先从 `pWin.window` 取出强局部 `host`：`close` 会把 `contentView` 置空，之后再取就拿不到了；
2. `[host close]`：子类先断开 delegate / contentView，再调用 `[super close]` 完成 AppKit 收尾；因为 `releasedWhenClosed = NO`，这里不释放对象；
3. `[pWin destroy]`：把 HWND 载体视图从父视图摘除，归还 HWND 的 `+1`；
4. `releaseHostOwnership`：归还 `createNsHostWindow` 取得的宿主窗口 `+1`，宿主窗口此时才析构。

强局部 `host` 保证第 4 步执行时窗口对象仍然有效；先销毁视图、再释放宿主窗口，避免宿主窗口析构时内容视图已经悬空。

## 4. iOS 的对应关系

`UIWindow` 没有 `releasedWhenClosed` 机制，所以不能照搬 `CFBridgingRetain / CFBridgingRelease`。iOS 侧对应的显式所有权是 `SUIView.hostWindow` 的 `strong` 属性：

- `createUIWindow` 创建 `UIWindow` 后保存到 `view.hostWindow`；
- `[window addSubview:view]` 又让 `UIWindow` 强持有视图，形成一个 **有意的引用环**：`SUIView ⇄ UIWindow`；
- 这个环保证根窗口在显示期间同时持有视图和宿主窗口；
- 销毁或改父时必须先打破环，否则宿主窗口或视图会残留。

因此 iOS 的修复重点是：**把打破引用环的入口收拢到 `-[SUIView releaseHostWindow]`**，并让关闭与改父两条路径都走它。

`releaseHostWindow` 的顺序是：

1. 用强局部 `window` 暂存宿主窗口；
2. `self.hostWindow = nil`，断开 `SUIView → UIWindow`；
3. `window.hidden = YES`，让窗口退出 `UIApplication.windows`；
4. `[self removeFromSuperview]`，断开 `UIWindow → SUIView`；
5. 方法返回时强局部释放，宿主窗口析构。

随后调用方再 `[view destroy]` 释放 HWND 的 `+1`。这与 macOS 的“先收尾宿主窗口、再释放 HWND 载体、最后归还宿主窗口所有权”是同一个时序模型，只是所有权载体从 `CFBridgingRetain` 换成了 `strong` 属性。

`closeUiWindow` 与 `setUiParent` 都必须调用 `releaseHostWindow`：前者是窗口真正销毁，后者是把根视图改成子视图；只改其中一条会留下另一条路径的引用环。

## 5. 不变量与回归风险

修复后 Apple 两端共同的不变量：

- HWND 句柄表的 `+1` 只由 `destroy` 归还；
- 宿主窗口的显式所有权只由创建路径取得、由释放路径归还；
- AppKit/UIKit 的宿主窗口状态收尾先于对象释放；
- 内容视图/载体视图先与宿主断开，再释放 HWND 的 `+1`。

容易回归的点：

- 再次覆盖 `NSWindow close` 但不调用 `[super close]`；
- 把 `releasedWhenClosed` 改回 `YES`；
- 在 `closeNsWindow` 里先销毁视图再取 `pWin.window`；
- iOS 只改 `closeUiWindow`、忘记 `setUiParent`；
- iOS 用 `[window removeFromSuperview]` 断开子视图（应让 `SUIView` 自己 `removeFromSuperview`）；
- 在归还宿主窗口所有权之后才归还 HWND 的 `+1`。

macOS 已有 `window.*` GUI 烟测覆盖这条路径；判定标准是每次 `closeNsWindow` 日志都有对应的宿主窗口 `dealloc` 日志，且无过度释放崩溃。iOS 需要在真机或模拟器上人工创建/关闭根窗口、切换父子窗口，再确认 `SUIView dealloc` 与关闭次数配对。
