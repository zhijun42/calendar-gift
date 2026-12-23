# 第二阶段实板测试 · 从 microSD 播放六页 Pack

测试目标是确认真实素材能从卡上读取、解码、叠加日期和二维码，再参与现有横向拖动、回弹与曲目滚动。仅启用 `CALENDAR_PACK_DIR` 的构建会挂载卡、读取 Pack 并提供测试串口命令。普通构建仍从 Flash 读取素材。下列命令用 `CALENDAR_PACK_POOL=OFF` 复现第二阶段的固定顺序。[第三阶段](../pool/README.md)启用随机抽取与展示历史。

## 实测结果

2026-12-23，微雪 ESP32-S3-Touch-LCD-7，800×480，ESP-IDF 5.5.1，20 MHz SPI，FAT32。

- 本地 5 部电影、5 张专辑沿用原时段顺序循环两次，配合 5 对 Somewhere，得到 5 个 Pack、10 个时段、30 页。每个 Pack 有独立 UUID、修订号和 28 段 JPEG，包含六种专辑背景及对应曲目图。总计 9,078,516 字节。屏幕日期来自设备，文件没有指定展示日。
- 先核对了板载原程序、分区表和素材的摘要，仅烧录应用分区。安装时第 3 个文件第一次出现 SD 写入响应错误 0x108。改用 8 KiB 内部 DMA 缓冲并串行化文件读写，重试时复用校验通过的前两个文件。完成后重启，再次读回 5 个文件，SHA-256 均与 Mac 文件匹配。
- 同一时段分别从 SD、Flash、SD 加载，30 个页面对应的 800×480 RGB565 送显缓冲 CRC32 全部一致。专辑对照使用设备选中的墨灰背景。所有背景的 JPEG 都在 Mac 上解码并校验。首个 Pack 的早晚六页已从实板串口读回，早晚二维码均可解为京都塔 Apple 混合地图。曲目区上下各滚动 80 像素，回到顶部后缓冲校验值恢复。

| 页面 | 原固件相邻页准备 | SD 相邻页准备 | SD 首轮每次两秒拖动的画面更新次数（回弹、左、右） |
|---|---:|---:|---|
| 电影 | 102–114 ms | 198–268 ms | 78、77、77 |
| 音乐专辑 | 139–141 ms | 351–371 ms | 78、77、77 |
| Somewhere | 144–185 ms | 217–402 ms | 78、77、77 |

表中耗时取自相同脚本的两次对照，包含读图、解码与合成。缓存就绪后，三轮共 27 次 SD 拖动的目标时段和回弹均正确，扫描条带超时计数均为 0。第二轮刚启动的第一次电影拖动更新 59 次，其余 26 次为 76–78 次。一次额外复测因 USB 断开而中止，未计入通过数。重连并等 Wi-Fi 就绪后重新完成的第三轮平均更新 38.54 帧/秒。反复强制切换数据源时曾记录一次读图及解码合计约 1 秒。不能用缓存命中时的表现推断连续快速翻页的延迟。

串口手势调用与 GT911 共用的 `handle_touch`，`updates` 统计 RGB 扫描开始时采纳的新画面。抓帧来自板上送显缓冲。以上结果不覆盖手指实际触感或 LCD 的光学表现。

本次本地证据位于 `build-packs/`，包含 `baseline.log`、`install-dma.log`、`verify-after-reboot.log`、`compare-all.log`、`sd-drag.log`、`gestures.log`、`gestures-reconnected.log` 和 `frames/`。原应用副本在 `backup/before-pack-6fd0b56.bin`。这些本地文件不入库。

## 复测

先完成根目录 README 的日历素材构建，确认生成的 `main/calendar_assets.h` 和 `main/calendar_assets.bin` 包含 Somewhere。新版专辑固定使用墨灰。若从旧版升级，请同步烧录应用和新版内置素材，旧卡上的 Pack 可以继续使用。使用 ESP-IDF 环境，在仓库根目录执行。

```sh
.venv/bin/python tools/build_packs.py
.venv/bin/python -m unittest discover -s tests/packs -v
idf.py -B build-packs/firmware -D SDKCONFIG="$PWD/build-packs/firmware/sdkconfig" -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=OFF build
```

第一次测试前核对板型、备份原程序，确认设备分区表和 Flash 素材与构建输入一致。下列 `app-flash` 会更新应用分区，`install` 会在 microSD 的 `/LCD7P2/` 下创建文件。换成实际串口，不要在其他程序占用设备时运行。

```sh
PORT=/dev/cu.usbmodemXXXX
idf.py -B build-packs/firmware -D SDKCONFIG="$PWD/build-packs/firmware/sdkconfig" -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=OFF -p "$PORT" app-flash
.venv/bin/python tests/packs/check.py --port "$PORT" install
.venv/bin/python tests/packs/check.py --port "$PORT" verify
.venv/bin/python tests/packs/check.py --port "$PORT" compare
.venv/bin/python tests/packs/check.py --port "$PORT" gestures
.venv/bin/python tests/packs/check.py --port "$PORT" pages
.venv/bin/python tests/packs/check.py --port "$PORT" capture
```

安装时设备用 Flash 中已有的 JPEG 和测试目录的索引重建 Mac 上同一份二进制文件，先新建临时文件再读回校验并改名。同名文件只验证，不覆盖。安装和整卡文件校验会暂停交互，等待串口结束后再触摸。设备启动时优先读卡，每页核对头部和 JPEG 校验码，读卡失败回退到原来的 Flash 页面。拔卡前请断电。

复测时应保持日历界面空闲，避免触摸或相框投送干扰。Mac 上打开串口通常会触发复位。`capture` 等待 Wi-Fi 连接日志后，通过 UART1 传送当前日历的送显缓冲，检查 CRC32 后保存 PNG。可给 `gestures` 加 `--wait-online` 观察联网后的表现。各测试结束后重启可回到当前时段。

## 测试边界

- 试验用清单在 `build-packs/content/catalog.json`。第三阶段起，打包工具将稳定 UUID 保存在源素材目录的 `pack-ids.local.json`，内容变化时递增修订号。首次迁移时请使用未改动的原素材和旧清单。使用其他素材目录时，给 `tools/build_packs.py` 指定与渲染器相同来源的 `--cards /路径/cards.json`。
- 测试固件用构建时的校验信息限定允许加载的文件，沿用原展示顺序以便与 Flash 逐页对照。随机选组、展示历史、Wi-Fi 传输及完整清单的原子切换留给后续阶段。
- Pack v2 使用小端定长字段。前 1,024 字节包含魔数、格式版本、总长、UUID、修订号、经纬度、可选 UTF-8 地名及 8 项图片索引。每个时段依次存电影、Somewhere、墨灰专辑底图和曲目图。索引记录偏移、长度、CRC32、尺寸和曲目可视区域，后接原始 JPEG。
- 上方实测使用的 v1 包保留原有的 28 项索引。新版固件读取每个时段的第 7、8 段作为专辑底图和曲目图，并覆盖底图里的旧导航。旧固件不能播放 v2 包。
