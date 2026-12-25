# QuickArc 总体架构文档

> **依据**：圆桌决议书 `C:\Users\52249\.orca\roundtable\decisions\20261225-对标WinRAR解压缩软件.md`（**D1=A 已拍板**，**P0 门禁 PASS**）
> **项目代号**：`QuickArc` | **仓库路径**：`E:\workplace\antigravity\quickarc` | **定位**：个人自用起步（预留商业签名分发槽）

---

## 1. 设计目标与反 NanaZip「操作繁琐」硬标准

| NanaZip 典型痛点 | QuickArc 硬性设计标准 |
| :--- | :--- |
| 右键藏在二级子菜单、解压易散落或套娃 | **Win11 一级右键直出 4 项（零二级展开）**：`智能解压`（单根直出、多根建 `<包名>\`）、`解压到当前文件夹`、`解压到 <包名>\`、归档/普通文件自适应动作（`一键压为 <名>.zip` / `添加到压缩文件…`） |
| 动辄弹出 20+ 参数大表单，每次点确认 | **高频动作零确认弹窗直跑**：智能解压 / 解压到当前 / 解压到同名夹 / 一键压为 zip 点击即跑（仅轻量进度条）；`添加到压缩文件…` 默认只露 **4 项**（文件名 / 格式 / 档位 / 可选密码），高级参数默认折叠 |
| 系列加密包每次都要重复敲密码 | **可选 DPAPI 加密密码本**：主动开启后按 LRU 顺序静默自动试解（上限 20 条，随时可跳过改手输），磁盘不存明文 |
| 主界面陈旧、大包拖出卡死 Explorer | **WinRAR 经典高效主壳**：大图标工具栏 + 可折叠目录树 + `Backspace`/`Enter`/`Ctrl+E`/`F5` 快捷键 + **原生 OLE 异步拖出** |

---

## 2. 三模块隔离架构

```text
E:\workplace\antigravity\quickarc\
├── docs/
│   ├── ARCHITECTURE.md         # 本文件：总体架构、分期边界、2 周止损线、工具链基线
│   ├── IPC_CONTRACT.md         # QuickArc.UI ↔ ArchiveHelper 命名管道契约
│   ├── SHELL_CONTRACT.md       # ShellExt ↔ QuickArc.UI 双轨右键契约
│   ├── ACCEPTANCE_CRITERIA.md  # 3 条可机械验收标准与恶意样本矩阵
│   └── TASK_LIST.md            # T1~T6 任务清单
├── src/
│   ├── ArchiveHelper/          # [C++20 / CMake] 独立进程压缩引擎（动态加载 7z.dll + SID-ACL 命名管道 + PathSanitizer）
│   ├── ShellExt/               # [C++20 / CMake / COM] 双轨右键（Win11 IExplorerCommand + Sparse + 经典 IContextMenu）
│   ├── QuickArc.Core/          # [C# / net8.0-windows] IPC 客户端、智能解压规划、DPAPI 密码本、危险扩展名门禁
│   └── QuickArc.UI/            # [C# / WPF / net8.0-windows] WinRAR 极简薄壳 + 零弹窗进度器 + OLE 异步拖出
├── tests/
│   ├── ArchiveHelper.Tests/    # C++ 安全路径拦截 / 管道 ACL / 密码清零 / 真实归档测试
│   ├── ShellExt.Tests/         # C++ 菜单生成 / 扩展名判定 / targets-file 单测
│   └── QuickArc.UI.Tests/      # C# xUnit 单测 + 真实拉起 ArchiveHelper.exe 集成测试
├── packaging/SparsePackage/    # Win11 AppxManifest.xml 模板
├── third_party/                # 7-Zip-zstd x64 7z.dll + nlohmann/json.hpp（含 SHA-256 记录）
└── scripts/                    # build-all.ps1 / verify-mvp.ps1 / register-shell.ps1
```

---

## 3. 格式支持与只读边界（D1=A）

- **解压支持**：`zip`、`7z`、`rar`（RAR4/RAR5 含分卷只读解码）、`tar`、`gz`/`tgz`、`bz2`、`xz`、`zst`/`tzst`、`iso`。
- **打包支持**：`zip`、`7z`、`zst`、`tar`、`tar.gz`、`tar.zst`。
- **硬性只读边界**：
  - `.rar` 创建请求一律返回 `ERR_FORMAT_READONLY`（遵守 unRAR 许可，绝不实现 RAR 压缩器）。
  - `.rar`、`.iso` 及所有分卷包（如 `.001`、`.part1.rar`）一律只读，严禁原地回写。

---

## 4. 分期交付与 2 周止损线

- **MVP（一期，当前交付）**：
  - `ArchiveHelper` 独立进程 + SID-ACL 命名管道 + `PathSanitizer` + `MOTW` + `7z.dll` 引擎（`probe`/`list`/`extract`/`create`/`test`/`cancel`）；
  - `ShellExt` 双轨右键（经典 `IContextMenu` 默认可用 + Win11 `IExplorerCommand` + Sparse Package 自签注册脚本）；
  - `QuickArc.Core` + `QuickArc.UI`（零弹窗智能解压与一键压 zip、4 项极简压缩面板、WinRAR 主窗口、OLE 异步拖出、DPAPI 密码本、15 类危险扩展名拦截）。
- **v2（二期，MVP 验收后启动）**：
  - 可写包（单卷 `zip`、单卷非固实 `7z`、经空间预检 `≥ max(原包×2.5, 预估解压体积+原包)` 的单卷固实 `7z`）按 `entryIndex` 沙箱预览回写 + `.bak` 回滚；
  - 分卷创建预设与极少数新版 RAR5 样本的 `UnRAR.dll` 预留插件槽启用。
- **降级止损线**：若 Win11 Sparse 一级菜单签名/注册在任意环境受阻，无条件保留经典 `IContextMenu` 轨道作为主力降级通道，绝不阻塞日常使用。

---

## 5. 本机工具链基线

- OS：Windows 10/11 x64
- C++：Visual Studio 2022 BuildTools（MSVC `14.44.35207` + MSBuild + CMake + Windows SDK `10.0.22621.0`）
- .NET：`.NET 8 SDK`（x64，WPF `net8.0-windows`）
- 引擎：`7-Zip-zstd` x64 `7z.dll`（详见 `third_party/THIRD_PARTY_VERSIONS.md`）
