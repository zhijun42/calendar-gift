# ESP32 主动从 Mac 下载 Pack

完成局域网发布后，按[公网 IPv6 复测流程与实测结果](pack-ipv6.md)验证跨网下载。

这是同一局域网内的单次传输测试。Mac 与日历保持在能互访的局域网，日历继续使用已有的 microSD 内容池、播放记录和[第四阶段](pack-sync.md)的配对。固件只编入一个拉取来源。Mac 版没有 Cloudflare 地址、令牌或定时重试任务，原有云端文件不受影响。

## 使用已配对的 Mac

在项目根目录执行。先核对 Mac 的 `content.local/packages/catalog.json`，序号从 1 开始，下面只提供第 8 组。

```sh
.venv/bin/python tools/serve_packs.py --dir content.local/packages --only 8
```

1. 看到 `Ready` 后，让日历重新联网或重启，设备会主动请求清单。已有串口连接时也可以发送 `maccheck`，无需重启。测试版不在后台定期查找 Mac。
2. Mac 只监听访问日历所用的私网 IPv4 地址，端口为 9443。默认从 `calendar-gift.local` 获取板子地址。若日历关机或 mDNS 不可用，启动时加 `--peer <板子当前局域网IPv4>`。地址筛选之外还要求使用配对的客户端证书。
3. 服务只提供 `--only` 指定的清单和文件，接收对应清单的回执。未选中的文件留在原处。设备按 UUID 和修订号增补，不删除其他组，不替换当天的选择。相同内容再次请求时会跳过下载。
4. 收到与本次签名清单完全匹配的回执后服务自动关闭。默认等待 300 秒，可通过 `--timeout` 调整。输出的 `session_bytes` 是本次服务发送的 Pack 字节数，`downloaded` 和 `bytes` 来自设备保存的安装回执。重启后补交同一回执时，后两个值可以保持不变。
5. 用 `.venv/bin/python tools/publish.py --status` 检查设备当前清单。用串口 `history` 查看正式展示历史。若 Mac 休眠、Wi-Fi 断开或校验失败，保留原清单，重新运行服务并触发拉取即可。

## 首次安装

本实验以已经完成局域网配对的日历为基础。运行 `.venv/bin/python tools/serve_packs.py --setup`，会生成独立的双向 TLS 证书和 Mac 地址配置。配对目录 `pack-sync.local/` 和 `pack-mac.local/`、日志、Flash 备份与固件均应私下保存。Mac 服务端私钥和清单签名私钥留在电脑上。设备验证专用证书和签名清单，回执保存在独立的 NVS 命名空间。

Mac 地址变化后需要重新执行 `--setup` 并更新应用，已有证书会复用。可在路由器上为 Mac 保留局域网地址。这个测试不需要开放公网端口、配置域名或修改系统防火墙。

确认板型、应用分区、内置素材和对应种子一致，保存原程序备份后，在 ESP-IDF 5.5.1 环境中设置 `PORT` 为 UART1 的串口路径，执行以下命令。不要同时指定 `CALENDAR_CLOUD_DIR`。

```sh
idf.py -B build-mac/firmware -D SDKCONFIG="$PWD/build-mac/firmware/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;tools/pack-sync.defaults" \
  -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON \
  -D CALENDAR_SYNC_DIR="$PWD/pack-sync.local" -D CALENDAR_MAC_DIR="$PWD/pack-mac.local" \
  -p "$PORT" build app-flash
```

本版只在一次下载期间按字节范围恢复中断的传输。新的局域网任务从头下载缺失文件，不读取云端的 `.PRT` 残片。文件通过完整 SHA-256、格式、图像 CRC 和 JPEG 解码检查后才启用，清单切换沿用第四阶段机制。

## 验证

```sh
.venv/bin/python -B -m unittest discover -s tests/cloud -v
```

2026-12-24 的实板测试从 Mac 的第 8 组「摩纳哥」开始。ESP32 从第 0 字节下载了 1,772,643 字节，文件传输约 10.31 秒，从开始检查到确认约 16.35 秒。SD 清单从第 1 代 6 组变成第 2 代 7 组，原 6 组的 UUID、修订号、文件长度和 SHA-256 都未改变。重启后再次请求同一份清单，Mac 发送的 Pack 字节数为 0。

实板从 SD 卡预览了早晚六页，两个时段的专辑曲目均能滚动并回到初始位置。两张 Somewhere 二维码解析到同一处费尔蒙发夹弯，使用 Apple 混合地图。预览页日期只表示浏览位置，不会预定展示日。返回后第 5 组早场的画面校验值仍为 `85cfb04e`，两条正式展示历史保持一致。本机的串口记录、服务端日志和抓帧保存在 `build-mac/`。
