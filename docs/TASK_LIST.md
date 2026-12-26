# QuickArc 任务清单（T1–T6）

- [x] **T0｜架构与契约落盘**：完成 `ARCHITECTURE.md`、`IPC_CONTRACT.md`、`SHELL_CONTRACT.md`、`ACCEPTANCE_CRITERIA.md`、`TASK_LIST.md` 并登记 `PROGRESS_BOARD.md`。
- [x] **T1｜前置依赖就绪**：安装 `.NET 8 SDK`、拉取官方 `7-Zip-zstd` x64 `7z.dll` 与 `nlohmann/json.hpp` v3.11.3 并记录 SHA-256。
- [x] **T2｜`ArchiveHelper`（C++20 引擎进程）**：`SecureBuffer` + `PathSanitizer` + `MotwUtil` + `SevenZipAbi` + `SevenZipEngine` + SID-ACL `FILE_FLAG_OVERLAPPED` `NamedPipeServer` + `ArchiveHelper.Tests`。
- [x] **T3｜`ShellExt`（C++20 双轨 COM）**：`ShellExtCore` + 经典 `IContextMenu` + Win11 `IExplorerCommand` + `SparsePackage` 清单 + `register-shell.ps1` + `ShellExt.Tests` + 零 CLR 校验。
- [x] **T4｜`QuickArc.Core` & `QuickArc.UI`（WPF / .NET 8）**：命名管道客户端、智能解压规划、DPAPI 密码本、危险扩展名门禁、零弹窗进度器、极简 4 项压缩框、WinRAR 主窗口、OLE 异步拖出、xUnit 单测与真实 IPC 集成测试。
- [x] **T5｜一键构建与端到端验收**：`scripts/build-all.ps1` + `scripts/verify-mvp.ps1` 全部 PASS，产物归集 `dist/QuickArc/`，更新 `PROGRESS_BOARD.md`。
- [x] **T6｜v2 二期（已落地）**：可写单卷包按 `entryIndex` 沙箱预览写回（固实 7z 空间预检 + `.bak` 原子回滚 + MOTW 保留）、包内增删改、分卷创建/读取（`.001/.002`）、10 种可写格式（`zip/7z/zst/tar.zst/tar.gz/tar.xz/tar.bz2/tar/xz/wim`）、AES-256 ZIP、固实开关、线程数、完整性校验、移入回收站、提取选中与 6 色分色压缩包图标关联。
