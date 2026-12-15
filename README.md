# StartGlass —— 让 Windows 11 开始菜单透明

<img src="assets/icon.png" width="88" align="right" alt="StartGlass">

常驻托盘的 Windows 11 开始菜单美化小工具：把开始菜单（以及搜索窗口）的背景改成**完全透明**或**可调浓度的亚克力模糊**，退出或关闭开关时恢复系统默认外观。注入方式参考 Windhawk 的 XAML 诊断思路，但**不需要安装 Windhawk，也不需要管理员权限**。

- 托盘宿主是纯 Win32 单文件 exe（约 530 KB，静态链接，无运行库依赖）
- 注入模块（C++/WinRT）内嵌在 exe 资源里，运行时释放到目标数据目录，随开始菜单进程启动/重启自动重新注入
- 支持开机自启（写 `HKCU\Software\Microsoft\Windows\CurrentVersion\Run`）
- 两种模式：完全透明、亚克力（浓度 10%–80% 可调、6 位十六进制色调可调）

## 下载与安装

从 [Releases](../../releases/latest) 下载 `StartGlass.exe`，放到一个本地固定目录（推荐 `%LOCALAPPDATA%\StartGlass\StartGlass.exe`），双击运行即可。托盘出现图标后生效，打开开始菜单即可看到效果。

首次运行如果出现「Windows 已保护你的电脑」，点 **更多信息 → 仍要运行** 即可（程序未签名，属于正常提示；也可以在文件属性里勾选「解除锁定」）。

开机自启：**右键托盘图标 → 勾选「开机自启」**（立刻生效，无需重启）。

> 不要把 exe 放在沙箱目录、网络盘或某些同步盘里运行——Windows 可能降低进程完整性级别，导致程序无法写目标目录或注入开始菜单进程（见下文「权限与兼容性」）。

## 怎么用

| 操作 | 效果 |
| --- | --- |
| 左键双击托盘图标 | 切换启用 / 禁用透明效果 |
| 右键托盘图标 | 菜单：启用透明效果、完全透明、亚克力模糊、亚克力浓度（10%–80%）、开机自启、写入日志、退出 |

- **完全透明**：开始菜单背景设为透明，并隐藏覆盖在上面的着色层，图标直接浮在背景上。
- **亚克力模糊**：使用系统 HostBackdrop 亚克力画刷，可调浓度（越低越通透）与颜色（`RRGGBB`），效果为“壁纸模糊 + 自定义色调”。
- 切换模式或调整浓度**立即生效**；取消「启用透明效果」、右键「退出」或 `--exit` 都会恢复系统原本外观。
- 设置保存在 `HKCU\Software\StartGlass`（`Enabled`、`Mode`、`TintOpacity`、`TintColor`、`Log`）。

## 命令行（可选）

```
StartGlass.exe                          正常后台常驻
StartGlass.exe --toggle                 切换启用状态
StartGlass.exe --enable / --disable     启用 / 禁用（立即生效并通知已注入的进程）
StartGlass.exe --mode clear|acrylic     切换透明 / 亚克力模式
StartGlass.exe --opacity 10..80         设置亚克力浓度（百分比）
StartGlass.exe --color RRGGBB           设置亚克力色调（十六进制）
StartGlass.exe --exit                   让正在运行的实例退出
StartGlass.exe --autostart / --no-autostart   写 / 删开机自启
StartGlass.exe --log [--logfile <路径>] 写诊断日志（默认 %LOCALAPPDATA%\StartGlass\host.log）
```

## 原理

- **注入**：宿主每 500 ms 用 Toolhelp 枚举 `StartMenuExperienceHost.exe` 与 `SearchHost.exe`（Win11 24H2+ 的部分界面在 AppContainer 的 SearchHost 里）。把内嵌的 mod DLL 释放到目标进程可读的目录后，用 `CreateRemoteThread(LoadLibraryW)` 注入：
  - 普通目标 → `%LOCALAPPDATA%\StartGlass\StartGlassMod_<哈希>.dll`
  - AppContainer 目标（SearchHost）→ `%LOCALAPPDATA%\Packages\<PackageFamilyName>\AC\StartGlass\`
- **XAML 诊断**：mod 在进程内等 `Windows.UI.Core.CoreWindow` 出现，然后调用 `Windows.UI.Xaml.dll` 的 `InitializeXamlDiagnosticsEx`，让 XAML 加载我们的 TAP DLL（`IObjectWithSite`），拿到 `IXamlDiagnostics` / `IVisualTreeService3`，用 `AdviseVisualTreeChange` 订阅可视化树变化（`IVisualTreeServiceCallback2`）。
- **禁用合成诊断**：订阅前用 MinHook 挂 `kernelbase!RegOpenKeyExW` / `RegQueryValueExW`，仅在线程局部的“即将订阅”标志为真时，把 `HKLM\Software\Microsoft\XAML\Debug` 的 `DisableCompositionDiag` 报告为 `1`，避免 XAML 诊断在遍历 DirectComposition 时导致堆损坏（Windhawk 的 mod 也这么做）。
- **样式目标**：开始菜单的 `Border#AcrylicBorder`（背景）与 `Border#AcrylicOverlay`（着色覆盖层）；搜索窗口的 `Border#AppBorder` / `Border#AccentAppBorder` 与 `Border#LayerBorder` / `Border#AccentLayerBorder`，以及 `Border#BorderElement`。
  - 完全透明：背景置空、覆盖层折叠；
  - 亚克力：在应用**自己的** `AcrylicBrush` 上就地改 `TintColor` / `TintOpacity` / `TintLuminosityOpacity`。运行时新建 `AcrylicBrush` 赋给已经渲染的元素拿不到背景模糊（表现为变透明），所以必须改造原画刷，还原时也依赖记录下来的原始画刷。
- **判断开始菜单是否打开**：开始菜单关闭时它的 CoreWindow 依然 `IsWindowVisible` 为真，因此改用**前台窗口**判断——开始菜单打开时前台是类名为 `Windows.UI.Core.CoreWindow` 的窗口，且属于 `SearchHost.exe` 或 `StartMenuExperienceHost.exe`。
- **记录原值**：只在菜单**第一次打开时机**（此时应用已完成自浅色到深色主题画刷的切换）记录原始背景/可见性；若之后发现应用又替换了画刷（例如主题异步切换），会把当前画刷当作新的“原始画刷”重新记录并再次套用样式，避免还原成青色/浅色。
- **配置传递**：AppContainer 里的 SearchHost 读不到宿主的 `HKCU\Software\StartGlass`，所以宿主把设置以二进制文件（魔数 `SGC1`，40 字节）写到每个目标的数据目录 `config.bin`，mod 轮询它（250 ms）；宿主退出或禁用时会把 `active` 写为 0，mod 立即还原。

## 已知限制

- 仅支持 **Windows 11**（在 26H2 / Build 26300、StartMenuExperienceHost 10.0.26100.9278 上测试通过）。Windows 10 的开始菜单不是 XAML 树，不适用。
- Windows 更新可能改动内部元素名/结构，导致样式失效。开启「写入日志」后可在 `%LOCALAPPDATA%\StartGlass\mod.log`（SearchHost 的在 `...\AC\StartGlass\mod.log`）看到元素列表排查。
- 亚克力模式是 HostBackdrop（壁纸模糊），不是 Windows 11 默认的云母材质；完全透明模式不模糊，下方窗口内容会直接透出来。
- 首次注入需要等目标进程启动（最多 1–2 秒）；随后第一次打开开始菜单时完成“记录原值 + 应用样式”。
- 替换 exe 后重启宿主时，如果 mod 版本有变化，宿主会重启开始菜单进程以加载新版（开始菜单会短暂闪烁）。
- 只影响开始菜单与搜索窗口，不修改任务栏搜索框的样式。

## 权限与兼容性

- Windows 11 x64，以当前用户权限运行，**不需要管理员**。
- 依赖向目标进程注入 DLL 以及写目标数据目录，要求宿主进程的完整性级别不低于目标。请把 exe 放在本地普通目录运行；从沙箱目录、部分网络盘启动时可能被降低完整性级别而失败。
- AppContainer 目标的数据目录 Host 会自动处理（位于 `%LOCALAPPDATA%\Packages\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\AC\StartGlass\`，使用应用包的身份，普通用户可写）。

## 卸载

1. 右键托盘图标 → 退出；
2. 删除 `%LOCALAPPDATA%\StartGlass\` 整个目录；
3. 删除 `%LOCALAPPDATA%\Packages\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\AC\StartGlass\`（如果存在）；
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
   ├─ startglass.cpp        托盘宿主（约 800 行）
   ├─ resource.h            资源 ID
   ├─ app.rc                图标 / 清单 / 内嵌 mod DLL / 版本信息
   ├─ app.manifest          PerMonitorV2、asInvoker、Win10/11 兼容声明
   ├─ icon.ico              多尺寸图标（16–256 px）
   └─ mod/
      ├─ startglass_mod.cpp 注入模块（C++/WinRT，XAML 诊断注入、样式与还原）
      ├─ StartGlassMod.def  导出 DllGetClassObject / DllCanUnloadNow
      └─ third_party/minhook/  MinHook（BSD-2-Clause）
```

## 致谢

- [Windhawk](https://github.com/ramensoftware/windhawk) 及其「Windows 11 Start Menu Styler」mod：XAML 诊断注入、`DisableCompositionDiag` 与样式目标均参考其公开实现。Windhawk 为 GPL-3.0，本项目的注入模块为独立实现。
- [MinHook](https://github.com/TsudaKageyu/minhook)（BSD-2-Clause）。

## 许可证

[MIT](LICENSE)
