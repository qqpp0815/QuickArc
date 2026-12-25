# QuickArc 命名管道 IPC 接口契约（`QuickArc.UI` ↔ `ArchiveHelper`）

- **协议版本**：`protocolVersion = 1`
- **隔离原则**：`ArchiveHelper.exe` 为独立 C++20 进程，动态加载 `7z.dll`，与 WPF UI 进程彻底隔离；崩溃、恶意畸形包解析漏洞绝不波及主 UI。

---

## 1. 传输与安全约束

1. **管道命名**：`\\.\pipe\QuickArc.Helper.<SessionId>.<128bitRandomHex>`（由 UI 启动时生成，经 `--pipe` 传入）。
2. **启动参数禁令**：`ArchiveHelper.exe` 仅接受 `--pipe <name>` 与可选 `--dll <7zDllPath>`，**严禁接受密码、环境变量或日志文件传密**。
3. **显式 ACL**：创建管道时构建 `SECURITY_ATTRIBUTES`，显式 DACL **仅授予当前进程用户 SID 完全读写权限**（`D:(A;;GA;;;<UserSID>)`），叠加 `PIPE_REJECT_REMOTE_CLIENTS`，阻止同机低权限账户与远程连接窃密/注入。
4. **密码内存清零**：C++ 侧所有密码存放于 `SecureStringBuffer`（禁用拷贝），析构及 `clear()` 必调用 `SecureZeroMemory`。
5. **二进制帧格式**：`[4 字节小端 uint32 payloadLen（上限 4 MiB）] + [UTF-8 JSON]`。

---

## 2. 统一消息信封

### 请求（UI → Helper）
```json
{
  "protocolVersion": 1,
  "requestId": "uuid-string",
  "method": "probe|list|extract|create|test|cancel",
  "params": {}
}
```

### 流式事件（Helper → UI）
```json
{
  "requestId": "uuid-string",
  "event": "progress|need_password|conflict",
  "data": {}
}
```
- `progress.data`：`{ "completedBytes": 123, "totalBytes": 456, "percent": 27, "currentFile": "a/b.txt" }`

### 终态响应（Helper → UI）
```json
{
  "requestId": "uuid-string",
  "ok": true,
  "code": "OK",
  "data": {},
  "errorMessage": ""
}
```

---

## 3. 方法定义（MVP 6 个 + v2 预留 2 个）

| 方法 | 主要入参 `params` | 主要出参 `data` | 说明 |
| :--- | :--- | :--- | :--- |
| `probe` | `{ archivePath }` | `{ format, isEncrypted, isMultiVolume, isSolid, entryCount, totalUncompressedBytes, smartLayout, suggestedFolderName, readOnlyReason }` | `smartLayout` ∈ `single_root_dir` / `single_root_file` / `multi_root` / `empty` |
| `list` | `{ archivePath, password?, passwordCandidates? }` | `{ entries: [{ entryIndex, path, size, packedSize, crc32, mtimeUtc, isDir, isEncrypted, isSymlink, safetyFlag }], caseCollisions: [...], matchedPasswordIndex? }` | `entryIndex` 为稳定包内索引，为 v2 回写奠基 |
| `extract` | `{ archivePath, destDir, mode: "smart"\|"here"\|"to_folder"\|"selected", entryIndices?, conflictPolicy: "overwrite"\|"skip"\|"rename", password?, passwordCandidates?, inheritMotw: true, sandboxMode?: false }` | `{ extractedCount, resolvedOutputDir, matchedPasswordIndex?, motwApplied }` | 落盘前逐条经 `PathSanitizer` + symlink 检查 |
| `create` | `{ format: "zip"\|"7z"\|"zst"\|"tar"\|"tar.gz"\|"tar.zst", outputPath, inputPaths[], level: "fast"\|"normal"\|"ultra", password?, encryptHeaders?: false, volumeSizeBytes?: 0 }` | `{ outputPath, archiveBytes, entryCount }` | 若 `format == "rar"` 或扩展名为 `.rar`，**立即返回 `ERR_FORMAT_READONLY`** |
| `test` | `{ archivePath, password?, passwordCandidates? }` | `{ testedCount, passed: true, matchedPasswordIndex? }` | 仅解密校验 CRC，不向磁盘写入业务文件 |
| `cancel` | `{ targetRequestId }` | `{ cancelled: true }` | 设置目标请求取消标志，优雅中止并清理未完成临时文件 |
| `[v2] update_entries` | `{ archivePath, updates: [{ entryIndex, tempFilePath }], allowSolidOverwrite: false }` | `{ backupPath, updatedCount }` | 禁止 RAR/ISO/分卷；固实 7z 强制空间预检 `≥ max(原包×2.5, 预估解压体积+原包)` + `.bak` 回滚 + 继承 MOTW |
| `[v2] extract_entry_to_temp` | `{ archivePath, entryIndex, tempDir, password? }` | `{ tempFilePath }` | 供 OLE 异步拖出与沙箱预览按需提取（写 `ZoneId=3`） |

---

## 4. `PathSanitizer` 硬规则（任何一条命中即拒写）

1. 空路径、控制字符（`< 0x20`）。
2. 任意盘符绝对路径（`C:\...`）、前导 `/` 或 `\`、UNC 路径（`\\server\share`）。
3. Windows 设备前缀 `\\?\`、`\\.\`。
4. 任意位置的 ADS 冒号 `:`（例如 `a.txt:stream`）。
5. 任意路径段为 `..` 或 `.`（规范化前直接拦截 `..`）。
6. 任意路径段末尾带 `.` 或空格（例如 `evil.exe.`、`dir `）。
7. 任意路径段（去掉扩展名后、大小写不敏感）命中 Windows 保留设备名：`CON`、`PRN`、`AUX`、`NUL`、`COM1`–`COM9`、`LPT1`–`LPT9`。
8. 条目为 symlink / hardlink / Windows 重解析点（`kpidSymLink` / `kpidHardLink` / POSIX `S_IFLNK` / `FILE_ATTRIBUTE_REPARSE_POINT`）。
9. 拼接 `destRoot` 并调用 `GetFullPathNameW` 规范化后，必须严格以 `destRoot\` 开头（大小写不敏感），否则返回 `ERR_PATH_TRAVERSAL`。
10. 同目录出现仅大小写不同的条目（如 `a.txt` / `A.txt`），在 `list.caseCollisions` 中显式报告。

---

## 5. 标准错误码表

| 错误码 | 含义 |
| :--- | :--- |
| `OK` | 成功 |
| `ERR_INVALID_REQUEST` | JSON 格式或参数不合法 |
| `ERR_METHOD_UNKNOWN` | 未知方法或 v2 方法尚未启用 |
| `ERR_FILE_NOT_FOUND` | 归档或输入文件不存在 |
| `ERR_FORMAT_READONLY` | 请求创建 `.rar` 或原地修改 RAR / ISO / 分卷包 |
| `ERR_FORMAT_UNSUPPORTED` | 无法识别或 `7z.dll` 不支持该格式 |
| `ERR_PATH_TRAVERSAL` | 命中 `PathSanitizer` 路径逃逸/非法名拦截 |
| `ERR_SYMLINK_BLOCKED` | 归档条目包含符号链接/硬链接/重解析点 |
| `ERR_BAD_PASSWORD` | 密码缺失或所有候选密码均错误 |
| `ERR_ARCHIVE_CORRUPT` | CRC 校验失败或归档结构损坏 |
| `ERR_DISK_FULL` | 磁盘空间不足 |
| `ERR_FILE_LOCKED` | 目标文件被占用或杀软锁定 |
| `ERR_CASE_COLLISION` | 同目录存在大小写冲突条目 |
| `ERR_CANCELLED` | 用户主动取消 |
| `ERR_ENGINE_CRASH` | 引擎加载或执行内部异常 |
