# D-21 SD 卡报告（含 D-08 COM4 接线证据）

## D-08 COM4 实测

- `board_list_ports`：200，`payload:["COM4"]`。
- `board_connect {port:"COM4",baud:115200}`：200。
- 原始 ack 帧：
  - hex：`00 00 00 18 7B 22 74 79 70 65 22 3A 22 61 63 6B 22 2C 22 6F 6B 22 3A 74 72 75 65 7D`
  - JSON：`{"type":"ack","ok":true}`。
- 连续 `board_get_status` 返回真实数据：heap total 203532、free 约 45 KiB；PSRAM total 8375928、free 约 8.06 MB；8 个 flash 分区、15 个任务。
- Qt Board 页截图：`qt-app/build-s2/board.png`，四类指标全部渲染；flash used=0 明确显示无数据源，空文件列表显示无文件。
- 栈余阈值：<1024 字节红色，<2048 字节黄色；这是 UI 审查阈值，不是板端告警判据。
- 物理拔插 USB 未由工具执行，UART-5 未验证；页面具备错误断线和重新连接路径，但不写成已实测。
- D-08 未修改固件。

## D-21 改动

| 文件 | 改动 |
|---|---|
| `RoboMind-S3/main/Kconfig.projbuild` | 新增 `ROBOMIND_SD_SPI_HOST`，默认 2（SPI3） |
| `RoboMind-S3/main/sd_card.cpp` | Mount 使用 `CONFIG_ROBOMIND_SD_SPI_HOST` |
| `RoboMind-S3/main/main.cpp` | 在 camera 初始化之后、board_status_start 之前调用 Mount；失败仅日志并继续 |

未使用 `ESP_ERROR_CHECK` 包 Mount；未修改 whale/PPM/display/terminal_protocol。

## 备份与烧录

备份命令：

```powershell
C:\Espressif\python_env\idf6.0_py3.12_env\Scripts\python.exe -m esptool --port COM4 read_flash 0 0x400000 E:\Github Project\RoboMind-S3\build\board-round1\pre-sd-app-4mib.bin
```

- 备份大小：4,194,304 字节。
- SHA-256：`9FE159B810F6CE58A5F1F5F0F3E2B13092477E7344872751DE66D8C35E957938`。
- SD 固件构建成功，app `0x3434f0` 字节，分区余量 18%。
- COM4 烧录 bootloader / partition / ota_data / app，各段均 `Hash of data verified`。
- 首次构建受 Git Bash `MSYSTEM` 继承影响；清理 MSYS/Mingw 环境变量后成功，不是代码错误。

## SD-1~SD-5 实测边界

| # | 结果 | 证据 |
|---|---|---|
| SD-1 | **未验证挂载成功** | 运行日志没有取得 `SD mounted` 或 `sd_ok=1`；当前协议也无 `sd_ok` 字段 |
| SD-2 | **未验证容量** | 现有 BoardStatus 没有 SD 容量字段，不能编造 32 GB 数字 |
| SD-3 | **未验证拔卡后开机** | 未由工具拔卡或重新上电 |
| SD-4 | **未验证热插拔** | 未执行物理拔插；代码没有新增热插拔重挂逻辑 |
| SD-5 | 部分证据 | 状态任务持续包含 camera / WiFi / audio / terminal，状态帧持续到达；LCD 目检和音频播放未在本轮执行 |

烧录后 `files` 仍为 `[]`。这说明没有观测到文件内容，但不能单凭此区分“无卡、卡为空、挂载失败”。monitor 还因二进制帧与 GBK 控制台发生过 UnicodeEncodeError；原始状态数据仍可读。

未观察到必须回滚的退化，因此没有回滚备份；若后续实物发现 LCD/摄像头/WiFi/音频退化，应立即恢复上述备份。

## 结论

D-08 COM4 PC 侧链路已打通并可视化。D-21 已完成 SPI3 接入、备份、构建和烧录，但 **SD 功能本身未验收通过**，需要实物配合确认挂载日志、容量与拔卡降级。
