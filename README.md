# BiliDesktop

BiliDesktop 是一款面向 Windows 的哔哩哔哩视频下载与直播录制桌面工具。它使用原生 **Win32 + Windows Common Controls v6 (`comctl32.dll` 6.0)** 界面（C++20 原生构建，无 .NET / WPF / WinForms 依赖），支持下载队列、收藏夹备份、关键词自动下载和直播录制。

当前版本为 `v1.0.4`。

## 功能

- 通过视频链接、BV / AV 号、b23.tv 短链接或站内搜索查找视频；支持分 P、合集、番剧及部分课堂课程。
- 选择可用画质、视频编码和音质，下载音视频、单独的视频、音频或封面；支持为音频添加封面和元数据。
- 使用 aria2 下载，支持任务并发上限、排队、暂停、重试和批量操作；可配置默认下载目录。
- 查询 UP 主投稿、收藏夹，手动批量下载，或设置收藏夹定期备份和关键词自动下载（使用 Windows 内置 `winsqlite3.dll`）。
- 支持扫码或手动输入 Cookie 添加账号、使用 Windows DPAPI 加密保存多个账号和手动切换，完全兼容旧版配置与数据目录（`%LOCALAPPDATA%\BiliDesktop`）。
- 原生 C++ HTTP-FLV / HLS (fMP4 / TS) 直播录制与弹幕记录，支持直播间链接或 ID、自动录制、标准/原始模式、分段、开播后自动回溯补录（兼容进度条全程时移、CDN 历史缓存及下播后官方云端回放补全/浏览下载）和 FFmpeg 无损合并。
- 支持简体中文、繁体中文和英文实时切换，支持托盘后台运行、Per-Monitor DPI v2 和版本更新提示。

## 使用

完整解压后直接运行 `BiliDesktop.exe`（单文件原生 x64 可执行程序，静态链接运行时，仅依赖 Windows 系统组件及同目录 `vendor/` 中的 `aria2` / `ffmpeg`）。无需安装 .NET 或 VC++ Redistributable。

主窗口包含视频解析、搜索视频、搜索 UP 主、收藏夹、关键词查找和直播录制六个选项卡。展开「账号」可添加、验证或切换账号；下载目录、性能、User-Agent、语言及后台运行选项集中在「设置」中。

## 从源码构建

需要 Windows 10/11、CMake 3.24+、Ninja 以及 Visual Studio Build Tools (MSVC C++20) + Windows 10/11 SDK。

在 `x64 Native Tools Command Prompt` 或通过 `Publish-Windows.ps1` 构建：

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

或使用发布脚本生成自包含目录：

```powershell
./scripts/Publish-Windows.ps1 -FfmpegArchive <ffmpeg-9.0.2-essentials_build.zip>
```

## 参考和致谢

- [BililiveRecorder（录播姬）](https://github.com/BililiveRecorder/BililiveRecorder)：直播录制体验与设计参考。
- [bilibili-API-collect](https://github.com/rinnein/bilibili-API-collect)：接口资料。
- [DownKyi（下载姬）](https://github.com/leiurayer/downkyi)、[BilibiliDown](https://github.com/QuanXplor/BilibiliDown)、[bilidown-web](https://github.com/firstack-it/bilidown-web)：功能和使用体验参考。
- [aria2](https://github.com/aria2/aria2)、[FFmpeg](https://ffmpeg.org/)、[nlohmann/json](https://github.com/nlohmann/json)、[QR-Code-generator](https://github.com/nayuki/QR-Code-generator)、[miniz](https://github.com/richgel999/miniz)。

## 许可证

本仓库代码许可证见 [LICENSE](LICENSE)。第三方组件许可文本见 `vendor/licenses/`、`vendor/aria2/` 与 `vendor/ffmpeg/`。
