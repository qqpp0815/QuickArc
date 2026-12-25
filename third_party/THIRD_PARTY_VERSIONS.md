# 第三方依赖版本与校验值

| 组件 | 版本 | 来源 | SHA-256 |
| :--- | :--- | :--- | :--- |
| `7-Zip-zstd` x64 `7z.dll` | `v26.05-v1.5.7-R1` | `https://github.com/mcmilk/7-Zip-zstd/releases/tag/v26.05-v1.5.7-R1` | `D480E5F7ACF03183DC8CD9FE341A06D34E768B3C6606C0DB4AEC2A7D0EB5098E` (5,186,048 B) |
| `7z26.05-zstd-x64.exe` (原始安装包) | `v26.05-v1.5.7-R1` | 同上 | `430E398037520A52A35DEDF45472EB3EA62073B7BF53BFDD37D2B663F50F5530` (3,358,131 B) |
| `nlohmann/json.hpp` | `v3.11.3` | `https://github.com/nlohmann/json/releases/tag/v3.11.3` | `9BEA4C8066EF4A1C206B2BE5A36302F8926F7FDC6087AF5D20B417D0CF103EA6` (919,975 B) |
| `.NET SDK` | `8.0.428` | `winget Microsoft.DotNet.SDK.8` | Microsoft 官方校验通过 |

> 许可提示：`7-Zip-zstd` 内置 unRAR 解码代码仅用于解压（只读 RAR4/RAR5），QuickArc 严格遵守 D1=A 决议，拒绝一切 `.rar` 创建请求。
