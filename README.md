# QuickArc

> 对标 WinRAR 操作效率、无广告、进程隔离安全架构的 Windows 极速解压缩工具（**v2.1.0**）。

## 核心特性
- **真单文件绿色便携**：
  - 标准版 `dist\QuickArc.exe`（约 **3.4 MB**，复用本机 `.NET 8 Desktop Runtime`）
  - 零依赖自包含版 `dist-standalone\QuickArc-Standalone.exe`（拷到任何 Win10/11 x64 电脑双击即用）
- **三模块安全隔离**：`QuickArc.UI` (WPF / .NET 8) ↔ SID-ACL 异步命名管道 ↔ 独立 C++20 `ArchiveHelper.exe`（`7z.dll` + 可选 `UnRAR64.dll` 降级槽）+ 纯 C++20 Zero-CLR `ShellExt`。
- **格式与合规（D1=A）**：
  - **解压/浏览（25+ 种）**：`zip / 7z / rar (RAR4/RAR5/分卷只读) / tar / gz / tgz / bz2 / tbz2 / xz / txz / zst / tzst / iso / cab / wim / lzma / arj / lzh / rpm / deb / dmg / vhd / vhdx / 001 / r00 / z01`
  - **打包（10 种）**：`zip / 7z / zst / tar.zst / tar.gz / tar.xz / tar.bz2 / tar / xz / wim`（支持 **AES-256 ZIP**、**固实 7z 开关**、**加密文件名**、**分卷 `.001/.002` 创建与读取**、**CPU 线程控制**、**压缩后完整性校验**、**成功后源文件移入回收站**）
- **WinRAR 级零繁琐体验**：
  - 右键自适应动作（智能解压防套娃/防散落、一键压 zip、4 项极简压缩弹窗）
  - 包内直接增删改 + 沙箱编辑保存自动写回（固实 7z 空间预检 + `.bak` 原子回滚 + MOTW 继承）
  - Fluent 浅色/深色双主题（DWM 原生深色标题栏）、实时搜索、排序、实时速度/ETA/任务栏进度、OLE 异步拖出、DPAPI 密码本
  - 内置 6 色分色压缩包图标（`ZIP / 7Z / RAR / ZST / TAR / ISO`）与免管理员 `HKCU` 文件关联管理器
  - **v2.1 实用增强**：包内图片直接预览（自然排序 / 缩放 / 旋转 / 快捷键 / LRU 预读）、批量解压多个压缩包（向导 + 多包右键菜单）、损坏/截断 ZIP 修复（重建中央目录并过滤危险路径）、免安装自解压包 `.exe`（纯原生 C++ `QuickArcSfx.exe`，零依赖）、ZIP/RAR 压缩包注释（ZIP 支持新建写入与原地编辑保存，原子替换保留 MOTW）

## 实测吞吐基准（116.4 MB 混合语料 / 16 线程）
| 格式 / 档位 | 压缩速度 | 解压速度 |
| :--- | ---: | ---: |
| `tar.zst (fast)` | **755.2 MB/s** | **408.9 MB/s** |
| `zip (store)` | **584.3 MB/s** | **507.9 MB/s** |
| `tar.zst (normal)` | **564.6 MB/s** | **407.0 MB/s** |
| `7z (fast)` | **188.5 MB/s** | **568.1 MB/s** |
| `zip (fast)` | **169.7 MB/s** | **488.2 MB/s** |

## 常用脚本
```powershell
# 生成应用图标、6 色压缩包图标与 MSIX Logo
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\generate-icon.ps1

# 构建标准单文件版（dist\QuickArc.exe）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build-all.ps1

# 构建零依赖全自包含单文件版（dist-standalone\QuickArc-Standalone.exe）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build-all.ps1 -SelfContained -OutputDir dist-standalone -OutputName QuickArc-Standalone.exe

# 验收测试（CTest + Zero-CLR + xUnit/IPC + 单文件校验）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\verify-mvp.ps1

# 主流软件双向对通验证（bsdtar / .NET ZipFile / Python 3）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\verify-interop.ps1

# 速度基准测试
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\benchmark-speed.ps1

# 安装 Win11 一级右键菜单（自动请求 UAC 信任本地自签证书并注册 Sparse Package）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\install-win11-menu.ps1

# 推送至 GitHub（需先运行 gh auth login）
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\publish-github.ps1 -RepoName QuickArc -Private
```

## 可选 `UnRAR64.dll` 降级插件槽
详见 [docs/UNRAR_PLUGIN.md](docs/UNRAR_PLUGIN.md)。将 RARLAB 官方 `UnRAR64.dll` 放入 `%LOCALAPPDATA%\QuickArc\plugins\` 即可自动生效。
