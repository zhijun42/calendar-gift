# 第三阶段 · 随机内容池与断电恢复

设备从本机可读取的 Pack 中随机选取一组，按 UUID 去重。以用户设置的早场开始时间起算一天，晚场沿用当天的 Pack。首次正式展示才会选取内容，连续关机或一直停在相框模式不会补抽。手动翻页和后台预加载都不写历史。历史中间有空白日期时，向前回看直接跳到上一次有记录的日期。超出历史范围时沿用临时预览。

本轮已用完时，下一次抽取开启新一轮。池内至少有两个可用 ID 时，首抽避开上轮最后一个 ID。只有一个可用时允许复用。固件在启动及安装清单时核对文件是否存在和长度，实际读取时再检查文件头、JPEG 校验码与解码结果。首屏加载失败时本次运行暂时排除该候选。历史记录已存在但版本缺失时保留记录并回退到内置内容，不为同一天重抽。

## 持久化

- SD 卡的 `/LCD7P2/PLAY.LOG` 按展示日期递增。记录为 32 字节小端结构，包括 4 字节展示日（从 1970-01-01 起的天数）、16 字节 UUID、4 字节版本、4 字节轮次和 4 字节 CRC32。
- 首屏解码成功后写入、同步、关闭、重新打开并回读校验，随后才切屏。失败不消耗候选。NVS 的 `pack_last` 保留最近一条记录，`epoch` 保存最近校时或换场的时间。SD 历史有效时以其为准，只有在末条缺失且镜像有效、更新时才尝试补回。
- 启动时重建已用 ID，忽略不完整或校验失败的末条记录，下一次写入复用该位置。发现中间损坏或日期逆序时停止追加，保留原文件。镜像只能找回最后一条，不能替代整卡备份。
- 断电后不能仅凭 ESP32 的计时器知道断电持续了多久。启动先用保存的时间和历史恢复，Wi-Fi 连接后发起 SNTP 校时。没有有效校时来源时，真实日期可能滞后。时区仍使用素材生成时的本地 UTC 偏移。

## 制作和部署

沿用[第二阶段的素材与 SD 卡](../packs/README.md)。`tools/build_packs.py` 在 `cards.json` 同目录保存 `pack-ids.local.json`，请与源素材一起备份。默认以早场素材 ID 作为组合键，想替换整组可在该组中显式设置新的 `pack_key`。同一键的内容修订沿用 UUID、递增版本。首次从旧清单迁移应使用未改变顺序和内容的原素材。重新打包之前，确保 `cards.json` 和 `main/calendar_assets.*` 属于同一批渲染结果。

从项目根目录激活 ESP-IDF 环境后运行。下列烧录命令适用于分区与内置素材均已匹配的第二阶段设备，先保留原程序备份。没有指定 `CALENDAR_PACK_DIR` 的普通构建继续使用 Flash 顺序。已指定目录时默认启用内容池，可用 `-D CALENDAR_PACK_POOL=OFF` 恢复第二阶段的对照模式。

```sh
.venv/bin/python tools/build_packs.py
PORT=/dev/cu.usbmodemXXXX
idf.py -B build-pool/live -D SDKCONFIG="$PWD/build-pool/live/sdkconfig" -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON build
idf.py -B build-pool/live -D SDKCONFIG="$PWD/build-pool/live/sdkconfig" -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON -p "$PORT" app-flash
```

当卡上缺少相应的 Pack 时，用第二阶段的 `install` 命令安装。当前固件只加载编译时已知的 Pack 与版本，后续 Wi-Fi 清单同步另行实现。正式版的 `poolinfo` 输出最近记录、总条数、可选数与阻塞状态，`history` 列出各日记录，`packinfo` 显示当前画面实际来源及校验值。

## 测试与检查

```sh
cmake -S tests/pool -B build-pool/host
cmake --build build-pool/host
ctest --test-dir build-pool/host --output-on-failure
.venv/bin/python -m unittest discover -s tests/pool -v
.venv/bin/python tests/pool/device.py --port "$PORT"
.venv/bin/python tests/packs/check.py --port "$PORT" pages
.venv/bin/python tests/packs/check.py --port "$PORT" gestures --wait-online
```

实板跨日测试必须用单独构建目录。在以上固件构建和烧录命令中将 `build-pool/live` 全部换成 `build-pool/test`，同时传入 `-D CALENDAR_POOL_SANDBOX=T1234567`。每次选一个尚未使用的、以 T 开头且最多 8 位的十六进制短名。先等首屏显示，然后运行 `.venv/bin/python tests/pool/device.py --port "$PORT" --sandbox`。测试以虚拟时段切换，不调用系统校时指令，也不写正式展示记录或 NVS 镜像。测试完成后重新烧录 live 应用。

### 2026-12-23 结果

- 主机 7 组 C 测试通过，包括 500 个展示日、历史回看、增补和修订、空池及单包、尾部损坏、中间损坏、写入失败和镜像恢复。另有 1 组 Python 测试验证身份迁移、重排、下架后重新加入和修订。
- 实板隔离日志 `T100A35A.LOG` 的前两轮依次为 3、5、1、4、2 和 5、3、1、2、4。跳过三天后没有补抽。第 11 条后追加 13 字节模拟半条写入，使用 RTS 复位，恢复原 11 条并成功写入第 12 条。此测试不模拟 FAT 元数据或整张卡损坏。
- 正式版选中第 3 组，读回 1 条正式历史，剩余 4 个。早晚六页、曲目滚动及联网后 9 次左右拖动和回弹均通过，历史条数未变化。再次复位后同日晚场电影的 RGB565 校验值仍为 `066e8520`。
- 实际断电 5 秒后重新接上 UART1，打开串口前局域网状态页已返回 HTTP 200。打开串口时又观察到一次启动。读取正式历史，展示日仍为 2026-12-23，Pack UUID 为 `65cef69d-82be-4049-8925-8f3b8c9243b8`，版本 1、轮次 1，历史 1 条、剩余 4 个。晚场电影从 SD 卡读取，画面 CRC32 仍为 `066e8520`。忽略启动计时后，断电前后 10 行记录完全一致。此项验证同日正常断电恢复，未在写入时切断供电。
- 日志保存在本地 `build-pool/`，包括 `test-cycle.log`、`before-power.log`、`after-power.log`、`live-pages.log`、`live-gestures.log` 和 `after-gestures.log`。第二阶段原程序备份为 `backup/before-pool-d62407f.bin`。
