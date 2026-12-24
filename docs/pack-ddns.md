# 第三阶段 · Mac 换网后用同一域名找到新地址

**实板通过。** 2026-12-24，ESP32 一直连接家庭 Wi-Fi，Mac 从家庭 Wi-Fi 切换到了 iPhone 热点。板子在同一次启动中解析了同一个临时域名的两个 IPv6 地址，两次都直接从 Mac 下载并验证了「摩纳哥」。两轮之间没有重启、重刷或通过串口传入 Mac 地址。

## 哪些步骤已经验证

| 检查项 | 家庭 Wi-Fi | iPhone 热点 |
| --- | --- | --- |
| Mac 和板子所在网络 | 同一 IPv6 前缀 | 不同前缀，经网关路由 |
| 设备端 AAAA 查询耗时 | 0.008 秒 | 0.501 秒 |
| 文件下载 | 5.331 秒 | 19.785 秒 |
| 从板子开始检查到确认回执 | 6.612 秒 | 21.948 秒 |
| 传输量 | 1,772,643 字节 | 1,772,643 字节 |
| 双向 TLS、签名清单、整包 SHA-256、VFY1 回执 | 通过 | 通过 |

两轮都从第 0 字节开始，分别只有一次文件请求。第二次检查在第一次开始后 217.281 秒触发。记录的 TTL 设为 60 秒，旧缓存有时间到期。本次没有测量各地 DNS 的传播延迟，也没有证明在一分钟内一定可以切换。串口输出的短指纹用来区分地址，身份验证仍依靠配对证书和清单签名。

Mac 自动选取默认 IPv6 接口的有效非临时地址。测试时按用户选择，通过 Cloudflare 控制台手动创建、更新并删除同一条仅 DNS 的 AAAA 记录。图片没有经过 Cloudflare 代理。恢复后通过名称筛选确认记录消失，区域内总记录数回到测试前的 5 条。原域名存在通配符，删除精确记录后仍可能解析到其他地址。本次重新查询已不包含两个测试地址。

板子按串口 `maccheck` 触发查询，Mac 服务在每轮开始前单独启动并限制来源为实板当前 IPv6。还没有验证无人值守的定时发现、自动更新公网 DNS 或板子本身换网。局域网内另做了 `.local` 组播 DNS 对照，Mac 可解析，ESP32 未取得 AAAA。此次可复现的成功路径使用普通 DNS。

## 复测

先按[第二阶段](pack-ipv6.md)确认配对、单包签名清单、分区和当前 Flash 素材，保留可恢复的应用备份。以下命令使用专门、可清理的测试名称 `HOSTNAME6`，串口 `PORT` 指向板子的 UART1。不要把家庭公网地址、域名令牌或生成的固件提交到仓库。

```sh
.venv/bin/python tools/serve_packs.py --verify-host "$HOSTNAME6" --setup
idf.py -B build-ddns/verify -D SDKCONFIG="$PWD/build-ddns/verify/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;tools/pack-sync.defaults;tools/pack-ipv6.defaults" \
  -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON \
  -D CALENDAR_SYNC_DIR="$PWD/pack-sync.local" -D CALENDAR_MAC_DIR="$PWD/pack-mac.local" \
  -D CALENDAR_MAC_IPV6_TEST=ON -D CALENDAR_MAC_DNS_TEST=ON -p "$PORT" build app-flash
```

1. 设备联网后通过串口 `macip` 取得板子的全局 IPv6 地址，记为 `BOARD6`。保留串口连接。打开新的串口会话可能导致板子复位。
2. 在 Mac 本机运行 `.venv/bin/python -c 'from tools.serve_packs import select_mac_ipv6; print(select_mac_ipv6())'`。将这个地址填到专用 AAAA 记录，代理状态为 DNS only。在测试期间，知道域名的人可以查询到该地址。
3. 启动本轮服务。看到 `Ready` 后发送 `maccheck`。确认设备输出 AAAA 指纹和完整文件校验结果，服务端收到验证回执。服务自行退出。

```sh
.venv/bin/python tools/serve_packs.py --verify-host "$HOSTNAME6" --peer "$BOARD6" --only 8
```

4. Mac 切换网络后再次读取地址，更新同名 AAAA，等待旧缓存过期，使用同一固件重复第 3 步。比较两轮地址指纹、Mac 实际接受的来源和接收字节数。
5. 删除新建的测试记录，确认不存在同名精确记录，核对服务已关闭。恢复原应用后检查历史与当前画面。

## 自动更新与清理

另提供可选的临时更新工具 `tools/pack_ddns.py`。它仅处理形如 `lcd7-v6-<16 位随机十六进制>.<域名>` 的新名称，依赖上面生成的 `pack-mac.local/hostname.txt`。在 Mac 通过环境变量 `CLOUDFLARE_DNS_API_TOKEN` 提供仅限目标区域的 DNS 编辑权限，固件不读取该变量。手动操作控制台时不要同时运行此工具。

```sh
.venv/bin/python tools/pack_ddns.py --zone-id "$ZONE_ID" --seconds 600
.venv/bin/python -B -m unittest discover -s tests/cloud -p 'test_ddns.py' -v
```

工具每 5 秒检查 Mac 的地址，拒绝覆盖已存在的名称。仅修改本次创建且标记与记录 ID 均匹配的 AAAA。超时、正常停止或异常退出时尝试删除并回读。进程被强制杀死、电脑断电或持续断网时，需要在控制台核对残留记录。自动写入与清理只通过了模拟 API 测试，本次没有提供或使用真实 DNS 令牌。

## 本机验证记录

测试结束后，已恢复原应用。7 组 Pack、2 条历史、清单代次、早场画面校验值均与实验前相符。测试期间没有新增正式展示记录。日志位于本机 `build-ddns/public-run.log`、`build-ddns/local-run.log` 和 `build-ddns/boot-after.log`。
