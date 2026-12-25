# QuickArc 双轨右键菜单契约（`ShellExt` ↔ `QuickArc.UI`）

---

## 1. 零 CLR 注入红线

- `QuickArcShellExt.dll` 为**纯原生 C++20 + Win32/Shell COM** 动态库。
- 严禁依赖或加载 `.NET CLR`（`mscoree.dll` / `hostfxr.dll` / `coreclr.dll`）到 `explorer.exe`。
- 通过 `dumpbin /dependents QuickArcShellExt.dll` 作为自动化验收门禁。

---

## 2. 双轨注册架构

| 轨道 | 实现接口 | 注册方式 | 适用场景 |
| :--- | :--- | :--- | :--- |
| **轨道 1（Win11 一级右键）** | `IExplorerCommand` + `IEnumExplorerCommand` | Sparse Package（`packaging/SparsePackage/AppxManifest.xml`）+ 本地自签信任证书（对外分发时换商业 CA / Azure Trusted Signing） | Windows 11 一级右键直达，告别二级折叠 |
| **轨道 2（经典降级菜单）** | `IShellExtInit` + `IContextMenu` | `HKCU\Software\Classes`（每用户免 UAC） | Windows 10、未信任证书环境、以及 Win11「显示更多选项」 |

---

## 3. 上下文自适应 4 项零繁琐菜单

### 选中内容含归档扩展名（`.zip/.7z/.rar/.tar/.gz/.tgz/.bz2/.xz/.zst/.tzst/.iso/.001`）
1. **`智能解压`** → `action = smart-extract`（零确认弹窗；单根直出不套娃，多根自动建 `<包名>\` 不散落）
2. **`解压到当前文件夹`** → `action = extract-here`（零确认弹窗）
3. **`解压到 <包名>\`** → `action = extract-to-folder`（零确认弹窗）
4. **`用 QuickArc 打开`** → `action = open`

### 选中普通文件 / 文件夹
1. **`一键压为 <名>.zip`** → `action = quick-zip`（零确认弹窗，单文件用文件名，多选用父目录名）
2. **`添加到压缩文件…`** → `action = add-to-archive`（极简 4 项面板：文件名 / 格式 / 档位 / 可选密码）

---

## 4. 安全传参协议（防 32KB 命令行溢出与注入）

1. `ShellExt` 在 `%LOCALAPPDATA%\QuickArc\invoke\<guid>.lst` 写入 **UTF-8（无 BOM）换行分隔的目标绝对路径清单**。
2. 以 `CreateProcessW` 直接拉起（不经过 `cmd.exe`）：
   ```text
   "<QuickArcDir>\QuickArc.UI.exe" --action <action> --targets-file "<lstPath>"
   ```
3. `QuickArc.UI` 读取 `<lstPath>` 后**立即删除该临时文件**；若单文件直传也支持直接双击传入归档路径 `QuickArc.UI.exe "<archivePath>"`。

---

## 5. 危险扩展名拦截清单（UI 双击预览强门禁）

以下 **15 类扩展名**（大小写不敏感、先去除尾随点与空格再判断）在主窗口双击时**一律禁止直接执行**，仅弹出安全警告并提示用户显式解压后自行检查：

`.exe` · `.bat` · `.cmd` · `.ps1` · `.vbs` · `.js` · `.jse` · `.msi` · `.msp` · `.scr` · `.pif` · `.lnk` · `.hta` · `.com` · `.reg`

所有沙箱预览落盘文件强制写入 NTFS ADS `Zone.Identifier`：
```ini
[ZoneTransfer]
ZoneId=3
```
