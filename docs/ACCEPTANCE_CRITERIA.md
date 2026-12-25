# QuickArc MVP 3 条可机械验收标准

> 本文件供 `scripts/verify-mvp.ps1` 与人工终审直接对照验证，每项均有明确 PASS/FAIL 判据。

---

## 验收标准 1｜引擎隔离、安全防线与零命令行泄密
- **判据 1.1（`PathSanitizer` 与真实恶意 Zip 拦截）**：
  - 对 `../escape.txt`、`a/../../b.txt`、`C:\evil.txt`、`\\server\share\x`、`\\?\C:\a`、`a.txt:stream`、`evil.exe.`、`dir /a.txt`、`CON`、`CON.txt`、`NUL.log`、`COM1` 以及 POSIX symlink 条目，**100% 拦截并返回 `ERR_PATH_TRAVERSAL` / `ERR_SYMLINK_BLOCKED`**；
  - 真实恶意 `.zip` 解压后目标目录外 **零文件写入**、**进程零崩溃**；
  - 同目录大小写冲突（`a.txt` / `A.txt`）在 `list.caseCollisions` 中检出。
- **判据 1.2（命名管道安全与零密码泄密）**：
  - `ArchiveHelper` 命名管道 DACL 仅授权当前用户 SID（无 `Everyone` / `Anonymous` ACE），且启用 `PIPE_REJECT_REMOTE_CLIENTS`；
  - `SecureStringBuffer` 析构清零单测通过；
  - 带密码的 `7z` / `zip`（含加密包头）经管道正常创建/解密/解压，`ArchiveHelper.exe` 进程 `CommandLine` **零明文密码**。
- **判据 1.3（只读格式与 D1=A 边界）**：
  - 调用 `create` 指定 `format: "rar"` 或输出后缀 `.rar`，**100% 返回 `ERR_FORMAT_READONLY`**。

---

## 验收标准 2｜双轨右键直达与零繁琐智能解压
- **判据 2.1（智能解压零套娃零散落）**：
  - `single_root_dir` 样本（根下唯一文件夹 `foo/`）→ `smart-extract` 直接输出 `<dest>\foo\...`，**不套两层 `foo\foo\`**；
  - `single_root_file` 样本（根下唯一文件 `doc.txt`）→ `smart-extract` 直接输出 `<dest>\doc.txt`；
  - `multi_root` 样本（根下 `a.txt` + `b.txt`）→ `smart-extract` 自动建 `<dest>\<包名>\a.txt` 和 `b.txt`，**不散落**。
- **判据 2.2（一键压缩与 `--targets-file` 安全传参）**：
  - 普通文件通过 `quick-zip` 直接生成有效 `.zip`（零确认弹窗）；
  - `TargetsFileReader` 正确读取 UTF-8 中文路径并在读取后**自动删除 `.lst` 临时文件**。
- **判据 2.3（`ShellExt.dll` 零 CLR 依赖与双轨就绪）**：
  - `dumpbin /dependents QuickArcShellExt.dll` 输出中**不含 `mscoree.dll` / `hostfxr.dll` / `coreclr.dll`**；
  - `ShellExt.Tests.exe` 全部通过；提供 `scripts/register-shell.ps1` 支持 `-Mode Classic`（免 UAC）与 `-Mode Win11Dev`（本地自签 Sparse 一级右键）。

---

## 验收标准 3｜WinRAR 高效主壳、异步拖出与安全门禁
- **判据 3.1（DPAPI 加密密码本）**：
  - 主动开启后可将密码加密存储于 `%LOCALAPPDATA%\QuickArc\vault.dat`；
  - **断言磁盘文件字节流不含明文密码**；
  - 支持 LRU 上限 20 条，并可驱动 `ArchiveHelperClient` 自动试解加密包。
- **判据 3.2（15 类危险扩展名拦截与 MOTW）**：
  - `DangerFileGuard` 对 `.exe/.bat/.cmd/.ps1/.vbs/.js/.jse/.msi/.msp/.scr/.pif/.lnk/.hta/.com/.reg`（含大写与尾随点变体）**100% 拦截**，正常文档/图片放行；
  - 解压输出文件继承原包 `Zone.Identifier` ADS；沙箱预览模式写入 `ZoneId=3`。
- **判据 3.3（异步拖出与构建交付）**：
  - `AsyncArchiveDataObject` 实现 COM `IDataObject` + `IDataObjectAsyncCapability`；
  - `dist\QuickArc\` 下 `QuickArc.UI.exe`、`ArchiveHelper.exe`、`7z.dll`、`QuickArcShellExt.dll` 全部就绪，所有 C++ 与 C# 测试 **100% PASS**。
