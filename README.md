# StartGlass —— 让 Windows 11 开始菜单与系统面板透明

<img src="assets/icon.png" width="88" align="right" alt="StartGlass">

常驻托盘的 Windows 11 界面美化小工具：把开始菜单、搜索窗口、通知中心/日历、快速设置（控制中心）以及托盘「显示隐藏的图标」浮出层的背景改成**完全透明**或**可调浓度的亚克力模糊**，并支持自定义**圆角、边框、阴影、搜索框透明度**与内置主题，退出或关闭开关时恢复系统默认外观。注入方式参考 Windhawk 的 XAML 诊断思路，但**不需要安装 Windhawk，也不需要管理员权限**。

从 1.2.0 起，原来的 **DeskHide**（双击桌面空白处隐藏/显示桌面图标）已合并进本程序：只是一个托盘图标、一份开机自启，两个功能共用右键菜单。

- 托盘宿主是纯 Win32 单文件 exe（约 575 KB，静态链接，无运行库依赖）
- 注入模块（C++/WinRT）内嵌在 exe 资源里，运行时释放到目标数据目录，随开始菜单进程启动/重启自动重新注入
- 支持开机自启（写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`）
- 支持的面板：开始菜单（含搜索）、通知中心 / 日历、快速设置（控制中心）、托盘当前隐藏的图标浮出层
- 桌面图标：双击桌面空白处隐藏 / 显示桌面图标（也可在托盘菜单或命令行操作），退出时若图标是本程序隐藏的会自动恢复
- 两种模式：完全透明、亚克力（浓度 1%–100% 可调、默认 5%，6 位十六进制色调可调）
- 外观：圆角半径、边框宽度、阴影开关、搜索框透明度；内置主题：标准 / 毛玻璃 / 纯透 / 暗色 / Apple 风
- 「外观设置」窗口实时预览所有选项，取消可回滚；也可用托盘菜单或命令行切换主题与各项属性

## 下载与安装

从 [Releases](../../releases/latest) 下载 `StartGlass.exe`，放到一个本地固定目录（推荐 `%LOCALAPPDATA%\StartGlass\StartGlass.exe`），双击运行即可。托盘出现图标后生效，打开开始菜单即可看到效果。

首次运行如果出现「Windows 已保护你的电脑」，点 **更多信息 → 仍要运行** 即可（程序未签名，属于正常提示；也可以在文件属性里勾选「解除锁定」）。

开机自启：**右键托盘图标 → 勾选「开机自启」**（立刻生效，无需重启）。

> 不要把 exe 放在沙箱目录、网络盘或某些同步盘里运行——Windows 可能降低进程完整性级别，导致程序无法写目标目录或注入开始菜单进程（见下文「权限与兼容性」）。

## 怎么用

| 操作 | 效果 |
| --- | --- |
| 左键双击托盘图标 | 切换启用 / 禁用透明效果 |
| 双击桌面空白处 | 隐藏 / 显示桌面图标（点击落在图标上或已选中图标时不会触发） |
| 右键托盘图标 | 菜单：启用透明效果、完全透明、亚克力模糊、亚克力浓度（1%–80%，及「自定义…」）、主题（标准/毛玻璃/纯透/暗色/Apple 风）、外观设置…、隐藏/显示桌面图标、开机自启、写入日志、退出 |

- **完全透明**：开始菜单背景设为透明，并隐藏覆盖在上面的着色层，图标直接浮在背景上。
- **亚克力模糊**：在面板原有的 HostBackdrop 亚克力画刷上就地调整浓度（越低越通透）与颜色（`RRGGBB`），效果为“壁纸模糊 + 自定义色调”，开始菜单、通知中心、快速设置和托盘溢出层保持一致。
- **外观属性**：圆角半径（0–40 DIP，默认 8）、边框宽度（0–4，0 为关闭，浅色/深色底自动选白/黑边框）、阴影（开始菜单沿用系统原生阴影并随圆角重塑；其余面板用 ThemeShadow + 32 DIP 抬升）、搜索框透明度（0–100%，只影响搜索框背景元素）。亚克力模式下只对带背景的元素生效。
- **主题**：`standard`（标准，浓度 5、圆角 8）、`frosted`（毛玻璃，浓度 30、圆角 12、边框 1、阴影）、`clear`（纯透，完全透明模式）、`dark`（暗色，浓度 60、颜色 101010、圆角 10、边框 1、阴影、搜索框 20%）、`apple`（Apple 风，浓度 35、颜色 48484A、圆角 20、边框 1、阴影、搜索框 10%）。
- 切换模式、主题或调整任何属性**立即生效**；取消「启用透明效果」、右键「退出」或 `--exit` 都会恢复系统原本外观。
- **外观设置窗口**：修改即实时预览（不写注册表），「确定」保存，「取消」回滚到打开窗口前的状态，「恢复默认」填入标准主题参数。
- 设置保存在 `HKCU\Software\StartGlass`（`Enabled`、`Mode`、`TintOpacity`、`TintColor`、`CornerRadius`、`BorderWidth`、`Shadow`、`SearchTransparency`、`Log`）。

## 命令行（可选）

```
StartGlass.exe                          正常后台常驻
StartGlass.exe --toggle                 切换启用状态
StartGlass.exe --enable / --disable     启用 / 禁用（立即生效并通知已注入的进程）
StartGlass.exe --mode clear|acrylic     切换透明 / 亚克力模式
StartGlass.exe --opacity 1..100         设置亚克力浓度（百分比）
StartGlass.exe --color RRGGBB           设置亚克力色调（十六进制）
StartGlass.exe --theme standard|frosted|clear|dark|apple   应用内置主题
StartGlass.exe --radius 0..40           设置圆角半径（DIP）
StartGlass.exe --border 0..4            设置边框宽度（0 为关闭）
StartGlass.exe --shadow / --noshadow    打开 / 关闭阴影
StartGlass.exe --search 0..100          设置搜索框透明度（百分比）
StartGlass.exe --show-settings          打开外观设置窗口
StartGlass.exe --toggle-icons           切换桌面图标显示 / 隐藏（无需先启动托盘）
StartGlass.exe --hide-icons / --show-icons   隐藏 / 显示桌面图标
StartGlass.exe --exit                   让正在运行的实例退出
StartGlass.exe --autostart / --no-autostart   写 / 删开机自启
StartGlass.exe --log [--logfile <路径>] 写诊断日志（默认 %LOCALAPPDATA%\StartGlass\host.log）
```

## 原理

- **注入**：宿主每 500 ms 用 Toolhelp 枚举目标进程：`StartMenuExperienceHost.exe`、`SearchHost.exe`（部分界面在 AppContainer 的 SearchHost 里）、`ShellExperienceHost.exe`（通知中心 / 日历，AppContainer）、`ShellHost.exe`（快速设置 / 控制中心），以及**拥有任务栏窗口的那一个** `explorer.exe`（托盘隐藏图标浮出层，普通文件夹窗口不会被注入）。把内嵌的 mod DLL 释放到目标进程可读的目录后，用 `CreateRemoteThread(LoadLibraryW)` 注入：
  - 普通目标 → `%LOCALAPPDATA%\StartGlass\StartGlassMod_<哈希>.dll`
  - AppContainer 目标 → `%LOCALAPPDATA%\Packages\<PackageFamilyName>\AC\StartGlass\`
  - 处于挂起状态的 UWP 目标（ShellExperienceHost 空闲时会被系统挂起）会被跳过，等它被唤醒（例如打开通知中心）后再注入，避免远程线程阻塞导致进程崩溃。
- **XAML 诊断**：mod 在进程内等 `Windows.UI.Core.CoreWindow` 出现，然后调用 `Windows.UI.Xaml.dll` 的 `InitializeXamlDiagnosticsEx`，让 XAML 加载我们的 TAP DLL（`IObjectWithSite`），拿到 `IXamlDiagnostics` / `IVisualTreeService3`，用 `AdviseVisualTreeChange` 订阅可视化树变化（`IVisualTreeServiceCallback2`）。
- **禁用合成诊断**：订阅前用 MinHook 挂 `kernelbase!RegOpenKeyExW` / `RegQueryValueExW`，仅在线程局部的“即将订阅”标志为真时，把 `HKLM\Software\Microsoft\XAML\Debug` 的 `DisableCompositionDiag` 报告为 `1`，避免 XAML 诊断在遍历 DirectComposition 时导致堆损坏（Windhawk 的 mod 也这么做）。
- **多 UI 线程**：ShellExperienceHost 的通知中心 / 日历 XAML 在独立于 CoreWindow 的 UI 线程上创建，所以 mod 对每个触发回调的 XAML 线程分别记录元素、原值与 `DispatcherQueue`，宿主设置变化时通过队列广播到各线程。
- **样式目标**：开始菜单的 `Border#AcrylicBorder`（背景）与 `Border#AcrylicOverlay`（着色覆盖层）；搜索窗口的 `Border#AppBorder` / `Border#AccentAppBorder` 与 `Border#LayerBorder` / `Border#AccentLayerBorder`，以及 `Border#BorderElement`；通知中心/日历的 `Grid#NotificationCenterGrid`、`Grid#CalendarCenterGrid` 及若干透明层（如 `CalendarHeaderMinimizedOverlay`、`FocusGrid`）；快速设置的 `Grid#ControlCenterRegion`、`Grid#MediaTransportControlsRegion` 及 `MediaTransportControlsRoot`、`PageContent` 等透明层；托盘溢出层的 `Border#OverflowFlyoutBackgroundBorder`。
  - 完全透明：背景置空、覆盖层折叠；
  - 亚克力：在应用**自己的** `AcrylicBrush` 上就地改 `TintColor` / `TintOpacity` / `TintLuminosityOpacity`。运行时新建 `AcrylicBrush` 赋给已经渲染的元素拿不到背景模糊（表现为变透明），所以必须改造原画刷，还原时也依赖记录下来的原始画刷。多个元素可能共用同一个画刷对象，因此原值按画刷对象记录一份，避免互相覆盖导致还原失败。
- **判断开始菜单是否打开**：开始菜单关闭时它的 CoreWindow 依然 `IsWindowVisible` 为真，因此改用**前台窗口**判断——开始菜单打开时前台是类名为 `Windows.UI.Core.CoreWindow` 的窗口，且属于 `SearchHost.exe` 或 `StartMenuExperienceHost.exe`。
- **记录原值**：只在面板**第一次打开时机**（此时应用已完成自浅色到深色主题画刷的切换）记录原始背景/可见性；若之后发现应用又替换了画刷（例如主题异步切换），会把当前画刷当作新的“原始画刷”重新记录并再次套用样式，避免还原成青色/浅色。开始菜单通过前台窗口判断是否打开，其余面板常驻可见、直接应用。
- **配置传递**：AppContainer 里的目标读不到宿主的 `HKCU\Software\StartGlass`，所以宿主把设置以二进制文件（魔数 `SGC1`，版本 2，56 字节）写到每个目标的数据目录 `config.bin`，mod 轮询它（250 ms）；宿主退出或禁用时会把 `active` 写为 0，mod 立即还原。mod 同时兼容版本 1 的旧配置文件与注册表回退。
- **外观属性**：圆角通过 `Border`/`Grid`/`StackPanel` 的 `CornerRadius` 设置；边框通过 `BorderThickness` + 半透明 `BorderBrush`；开始菜单的原生阴影元素（`Border#StartDropShadow`，SearchHost 为 `Border#dropshadow`）被识别为独立类型并同步设置相同的圆角，其余面板的阴影通过 `UIElement.Shadow`（`ThemeShadow`）与 `Translation`（Z 抬升）；搜索框透明度通过给搜索框背景元素设置 `Opacity` 实现，且搜索框不再套用面板的边框/圆角/阴影（避免阴影错位）。所有属性都记录原始值，还原时逐一恢复。
- **桌面图标隐藏**（合并自 DeskHide）：用低级鼠标钩子（`WH_MOUSE_LL`，失败时降级为 10 ms 轮询）判断“在桌面空白处且没有选中图标”的两次快速左键点击，通过向桌面 `SHELLDLL_DefView` 发送资源管理器自身的 `WM_COMMAND 0x7402` 切换图标显示（失败时回退为 `ShowWindow`），状态与系统原生一致，退出 / 注销时自动恢复。

## 已知限制

- 仅支持 **Windows 11**（在 26H2 / Build 26300、StartMenuExperienceHost 10.0.26100.9278 上测试通过）。Windows 10 的开始菜单不是 XAML 树，不适用；不同 Windows 版本内部元素名可能不同。
- Windows 更新可能改动内部元素名/结构，导致样式失效。开启「写入日志」后可在 `%LOCALAPPDATA%\StartGlass\mod.log`（SearchHost 的在 `...\AC\StartGlass\mod.log`）看到元素列表排查。
- 亚克力模式是 HostBackdrop（壁纸模糊），不是 Windows 11 默认的云母材质；完全透明模式不模糊，下方窗口内容会直接透出来。
- 开始菜单 / 面板内的文字颜色由系统主题决定（深色主题下是白色），使用浅色调的亚克力或完全透明时文字对比度会下降，属于系统限制，本工具不修改文字颜色；可通过调高浓度或使用深色主题改善可读性。
- 首次注入需要等目标进程启动（最多 1–2 秒）；随后第一次打开开始菜单时完成“记录原值 + 应用样式”。
- 替换 exe 后重启宿主时，如果 mod 版本有变化，宿主会重启对应目标进程以加载新版（任务栏/资源管理器会随系统自动重启，开始菜单会短暂闪烁）。
- 只影响上述面板的背景与着色层，不修改任务栏本体图标、任务栏搜索框、系统托盘图标等其它界面的样式。
- ShellExperienceHost 在通知中心关闭后会被系统挂起，这是正常现象；此时注入的 mod 会随进程保留，下次打开通知中心时继续生效。
- 桌面图标双重点击只在“点击在桌面空白处且当前没有选中图标”时生效；如果所在环境权限不足导致无法操作桌面，会弹出托盘气泡提示。
- 从旧版 DeskHide 迁移：首次正常启动 StartGlass 时会自动结束正在运行的 DeskHide 并移除它的开机自启项，之后只需保留 StartGlass 的「开机自启」。

## 权限与兼容性

- Windows 11 x64，以当前用户权限运行，**不需要管理员**。
- 依赖向目标进程注入 DLL 以及写目标数据目录，要求宿主进程的完整性级别不低于目标。请把 exe 放在本地普通目录运行；从沙箱目录、部分网络盘启动时可能被降低完整性级别而失败。检测到低完整性级别时程序会弹窗提示。
- AppContainer 目标（SearchHost、ShellExperienceHost）的数据目录 Host 会自动处理（位于各自 `%LOCALAPPDATA%\Packages\<PackageFamilyName>\AC\StartGlass\`，使用应用包的身份，普通用户可写）。
- 向 `explorer.exe`（任务栏宿主）注入时会重启资源管理器来加载新版 mod（仅当 mod 版本变化时），这是正常现象。

## 卸载

1. 右键托盘图标 → 退出；
2. 删除 `%LOCALAPPDATA%\StartGlass\` 整个目录；
3. 删除各 AppContainer 目标的数据目录（如果存在）：
   `%LOCALAPPDATA%\Packages\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\AC\StartGlass\`（SearchHost）、
   `%LOCALAPPDATA%\Packages\Microsoft.Windows.ShellExperienceHost_cw5n1h2txyewy\AC\StartGlass\`（ShellExperienceHost）；
4. 若菜单里还勾着开机自启，退出前先取消勾选；或手动删除
   `HKCU\Software\Microsoft\Windows\CurrentVersion\Run` 下的 `StartGlass`；
5. 可选：删除 `HKCU\Software\StartGlass`。

## 从源码构建

需要：

- **Visual Studio**（含“使用 C++ 的桌面开发”工作负载）——编译注入模块（C++/WinRT + Windows SDK 10.0.26100+）
- **MinGW-w64**（g++ / windres，开发时用 g++ 14.2.0）——编译托盘宿主

```
powershell -ExecutionPolicy Bypass -File build.ps1
```

`-MinGWBin` 可指定 MinGW 的 bin 目录（默认自动探测 PATH、`D:\mingw64\bin`、`C:\msys64\mingw64\bin`、`C:\mingw64\bin`）。脚本先编译 `StartGlassMod.dll`，再用 windres 把 DLL 作为 RCDATA 资源嵌入宿主，最后生成 `build\StartGlass.exe`。

## 文件

```
StartGlass/
├─ build.ps1                构建脚本（MSVC 编译 mod + MinGW 编译宿主）
├─ README.md
├─ LICENSE
├─ assets/
│  └─ icon.png              README 图标
└─ src/
   ├─ startglass.cpp        托盘宿主（约 1700 行，含外观设置窗口与合并自 DeskHide 的桌面图标隐藏）
   ├─ resource.h            资源 ID
   ├─ app.rc                图标 / 清单 / 内嵌 mod DLL / 版本信息
   ├─ app.manifest          PerMonitorV2、asInvoker、Win10/11 兼容声明
   ├─ icon.ico              多尺寸图标（16–256 px）
   └─ mod/
      ├─ startglass_mod.cpp 注入模块（C++/WinRT，约 1200 行，XAML 诊断注入、样式与还原）
      ├─ StartGlassMod.def  导出 DllGetClassObject / DllCanUnloadNow
      └─ third_party/minhook/  MinHook（BSD-2-Clause）
```

## 致谢

- [Windhawk](https://github.com/ramensoftware/windhawk) 及其「Windows 11 Start Menu Styler」「Windows 11 Notification Center Styler」「Windows 11 Taskbar Styler」mod：XAML 诊断注入、`DisableCompositionDiag` 与各面板样式目标名参考其公开实现。Windhawk 为 GPL-3.0，本项目的注入模块为独立实现。
- 桌面图标隐藏逻辑合并自作者自己的 [DeskHide](https://github.com/yihu9925/DeskHide) 项目。
- [MinHook](https://github.com/TsudaKageyu/minhook)（BSD-2-Clause）。

## 许可证

[MIT](LICENSE)
