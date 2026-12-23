# 第四阶段 · 从 Mac 增量发布 Pack

当前这台设备已完成首次 USB 配对，Mac 和日历连接到可互访的同一局域网即可。设备在 `calendar-gift.local:8443` 提供双向证书认证的 HTTPS 服务。原来 iPhone 发单张照片的 HTTP 服务保持独立，地址、快捷指令和相框模式都不变。

## 日常使用

在仓库根目录运行。以下示例只选择电脑端清单中的第 7 个 Pack。

```sh
.venv/bin/python tools/publish.py --status
.venv/bin/python tools/publish.py --dir content.local/packages --only 7 --dry-run
.venv/bin/python tools/publish.py --dir content.local/packages --only 7
```

- `--status` 读取设备当前清单，列出活动组的 UUID、版本、字节数和 SHA-256。
- `--dir` 指定含 `catalog.json` 和对应 `.PAK` 文件的目录。省略时使用 `build-packs/content`。原图和排版工程留在 Mac。
- `--only` 按本地清单的顺序从 1 起计，可以传多个编号。**省略时会发布该目录中所有新增和修订的 Pack**。建议先加 `--dry-run` 查看差异。Mac 的序号和设备序号可能不同，身份以 UUID 为准。
- 同一 UUID、版本和文件摘要已存在时跳过。修订内容需保留 UUID 并递增版本。同版本内容冲突或版本倒退会被拒绝。没有选中的原有 Pack 会保留。
- 成功发布后 Mac 再读一次清单，核对代次和所有活动项目。若在最后一步断网，先运行 `--status`，再重跑同一条命令。完整校验过的文件可直接复用，部分文件从头重传。设备处于手势、菜单或配网操作中时可能暂缓启用，返回空闲日历页后重试。

新 Pack 入池后参与后续抽取。今天的 Pack 及其版本保持不变，向前预览不会写入展示历史。屏幕上预览时出现的日期仅表示浏览时段。

## 首次安装或更换板子

本项目的第四阶段基于已经完成[第三阶段](../tests/pool/README.md)的板子，沿用其分区、内置素材和卡上的基础 Pack。首次安装只更新应用分区。更换设备前先备份，并核实板型、分区和当前素材。以下命令需要在项目根目录、ESP-IDF 5.5.1 环境中执行。

1. 首次运行 `python tools/pair_publisher.py` 创建私有目录 `pack-sync.local/`。已有目录时跳过这一步。配对以首次 USB 安装为信任基础，不要求每次在屏幕上输入口令。
2. 编译和安装时使用单独的构建目录及配置文件，串口应替换成目标设备对应的 UART1。

```sh
PORT=/dev/cu.usbmodemXXXX
idf.py -B build-sync/firmware -D SDKCONFIG="$PWD/build-sync/firmware/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;tools/pack-sync.defaults" \
  -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON \
  -D CALENDAR_SYNC_DIR="$PWD/pack-sync.local" build
idf.py -B build-sync/firmware -D SDKCONFIG="$PWD/build-sync/firmware/sdkconfig" \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;tools/pack-sync.defaults" \
  -D CALENDAR_PACK_DIR="$PWD/build-packs/content" -D CALENDAR_PACK_POOL=ON \
  -D CALENDAR_SYNC_DIR="$PWD/pack-sync.local" -p "$PORT" app-flash
```

3. 等待日历自动连上 Wi-Fi，再用 `--status` 验证。普通 Flash 构建不启用发布服务。若使用其他配置烧录应用，需恢复上述同步构建才能重新接收。

请私下备份配对目录。Mac 的客户端私钥保留在本机，固件包含设备证书、设备私钥和本地 CA 证书。不要分享配对目录、生成的固件或 Flash 备份。CA 签发私钥没有保存，丢失配对密钥时需生成一套新凭据并重新通过 USB 安装。不要把这两个服务映射到公网。

## 传输与存储

1. Mac 先校验本地文件、各段 JPEG、曲目区域、地点与摘要。新版 LCDP v2 每包 8 段 JPEG，发布工具和新版固件也兼容原有的 v1 包。根据 `GET /v1/packs` 的设备清单生成变更列表。没有差异时只查清单，不上传文件或写 SD 卡。
2. `POST /v1/packs/plan` 提交原清单代次和待变更项目。设备拒绝过期代次、重复身份、版本倒退和短文件名碰撞。已在卡上完整暂存的文件重新校验后无需再传。
3. `PUT /v1/packs/file` 使用 8 KiB 缓冲流式写入临时文件。关闭后设备重新打开并校验索引、边界、每段 CRC32、JPEG 解码和完整 SHA-256。验证通过才改成最终文件名。包名由摘要生成，客户端不能指定 SD 路径。
4. `POST /v1/packs/commit` 核对本批变更摘要和全部文件的就绪状态。显示任务在空闲时排空预加载队列，写入并校验另一份清单，然后提交 NVS 代次并切换内存索引。旧版本仍供当天和历史回看使用。重启时先读选中的清单，损坏时尝试上一版或随固件提供的初始清单。

清单位于 `/LCD7P2/SYNC0.IDX` 与 `/LCD7P2/SYNC1.IDX`，独立于 `PLAY.LOG`。该版限制每批最多 64 个变更，每个文件最多 8 MiB、每段 JPEG 最多 512 KiB，曲目图最多 304×494 个像素。索引最多 4096 条，含旧版本。当前只提供增补和修订，未提供历史文件自动清理。上传中断电时可能留下未引用的临时文件。

## 实测与复测

2026-12-23，用本机的 `content.local/packages` 第 7 组「吉维尼」增补板上 5 组。Mac 通过 Wi-Fi 传输 2,034,357 字节，传输加设备校验共 12.6 秒。清单从第 0 代变成第 1 代，活动组数从 5 变为 6。再次发布该组和原始 5 组均传输 0 字节 Pack 数据。未配对连接、缺文件的提交、传到 64 KiB 时断开连接和损坏文件均未改变原清单。

设备重启后验证了第 6 个 Pack 的早晚六页、曲目滚动和两张 Apple 混合地图码。预览结束后回到冰岛晚场，画面校验值仍为 `066e8520`。历史总数仍为 1，本轮剩余 5 组。实板抓帧和日志位于本地 `build-sync/`。修订与旧版本回看用隔离的主机测试覆盖，未修改设备上的原始五组。本阶段没有在写卡过程中物理断电。

```sh
cmake -S tests/sync -B build-sync/host
cmake --build build-sync/host
ctest --test-dir build-sync/host --output-on-failure
.venv/bin/python -m unittest discover -s tests/sync -v
.venv/bin/python -m tests.pool.device --sync --port "$PORT"
```

需要复测异常传输时，可在已配对的测试板上运行 `.venv/bin/python -m tests.sync.device --dir <Pack目录> --only <尚未发布的编号>`。该脚本主动中断传输并发送损坏样本，不提交有效清单。
