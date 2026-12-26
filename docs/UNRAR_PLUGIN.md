# 可选插件槽：官方 `UnRAR64.dll` 降级引擎

QuickArc 默认使用 `7-Zip-zstd` 提供的 `7z.dll`（已覆盖 RAR4/RAR5 与分卷解码）。

若未来遇到极少数新版 RAR5 特性导致 `7z.dll` 暂时无法解码的样本，可直接放置 RARLAB 官方预编译 DLL 启用无缝降级，**无需重新编译 QuickArc**：

1. 从 RARLAB 官方页面下载 UnRAR 动态库（`UnRAR64.dll`）：
   - `https://www.rarlab.com/rar_add.htm`
2. 将 `UnRAR64.dll` 放到以下任意位置即可自动识别：
   - `%LOCALAPPDATA%\QuickArc\plugins\UnRAR64.dll`（推荐，升级 QuickArc 不丢失）
   - 或与 `ArchiveHelper.exe` 同目录
3. **安全与合规保障**：
   - `UnRarFallback` 仅用于只读解码（`Probe / List / Extract / Test`），绝不用于创建 `.rar`（遵守 D1=A 与 unRAR 许可）。
   - 解压前同样执行 `PathSanitizer` 越界/设备名/ADS 校验、符号链接拦截、MOTW 继承与内存密码擦除。
