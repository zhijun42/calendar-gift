# 桌面日历 Calendar Gift

给微雪 ESP32-S3-Touch-LCD-7 制作的 800×480 横屏桌面日历。早晚各展示一部电影和一张专辑。电影页以满幅剧照为底，显示日期、片名、年份、类型和幕后趣闻。专辑页左侧是 448×448 的封面，右上角的四张艺人照按 2×2 排列，每张 148×122。照片下方一次显示五首曲目，可上下滑动查看其余曲目。

横向拖动时，当前页和相邻页随手指移动，按住即可停在任意位置。慢拖超过屏幕宽度的 35% 后松手会翻组，短拖会回弹。快速甩动可以提前翻组，动画中再次按下可接着拖动。左滑看下一组，右滑看上一组，每次切换一个早晚时段。

专辑页固定使用墨灰背景，右下角的导航按钮等宽排列。轻点电影画面中部进入专辑，轻点封面中部或「电影」返回电影。曲目区上下滑动只滚动曲目。照片模式固定展示上次发送的照片。

打包了 [Somewhere](docs/somewhere-map.md) 时，专辑页右下角还有「世界」按钮。早场展示地点，晚场讲相关故事。两张卡右下角的二维码都能打开这个地点的 Apple 地图。轻点画面中部回到电影页。

在任意展示页轻点屏幕顶部五分之一（从上往下 96 像素，覆盖整行），打开底部的「日历 / 照片 / Wi-Fi 设置」菜单。再点顶部即可收起。点「Wi-Fi 设置」查看附近的网络，点选名称后用屏幕键盘输入密码，点「连接并保存」。切回日历会保留上一次收到的照片。重新通电后恢复到之前使用的日历或照片模式。

用 iPhone 自带的「照片」分享至「发送到桌面相框」，也可以从「桌面相框」相簿随机换图。局域网内无需配对码，能访问设备的其他人也能替换照片。请只接入信任的家庭网络。详见[照片投送指南](docs/photo-frame.md)。

## 构建

需要 ESP-IDF 5.5、Python 3.10 或以上，以及 Chromium。在 macOS 上，素材脚本可直接使用安装在「应用程序」里的 Google Chrome，以及系统的 Avenir Next 和华文黑体。其他系统请用 `CALENDAR_CJK_FONT` 指定带简体中文的字体文件，用于屏幕配网和中文网络名称。

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r tools/requirements.txt
.venv/bin/python tools/build_assets.py --preview examples/preview.html
```

激活 ESP-IDF 环境后编译固件。

```sh
idf.py build
```

在电脑上运行横向拖动测试可检查松手判定、动画中断、黑色间隔和每个像素位置的拼接。

```sh
cmake -S tests/swipe -B build-swipe-test
cmake --build build-swipe-test
ctest --test-dir build-swipe-test --output-on-failure
```

实板串口发送 `status` 可查看相邻页缓存是否就绪（`adjacent=1/1`）。在日历页发送 `dragtest` 模拟两秒拖动后回弹，也可发送 `dragtest next` 或 `dragtest previous` 测试翻组。`updates` 是拖动期间屏幕开始扫描的新画面数，`late` 记录填充耗时超过一段扫描预算的次数。

## microSD 内容池

使用 [Mac 局域网服务](docs/pack-mac.md)时，ESP32 主动从配对的 Mac 拉取指定的 Pack。这版固件不会连接 Cloudflare，设备通过校验并回传确认后，Mac 端自动停止服务。

已安装第四阶段固件的日历可以从配对的 Mac 接收 [Wi-Fi 增量发布](docs/pack-sync.md)。在项目根目录运行 `.venv/bin/python tools/publish.py --status` 查询当前清单。日常增补已有的 Pack 文件无需 USB、重新编译或重启。

使用 [Pack 构建与安装流程](tests/packs/README.md)准备 SD 卡后，可以启用[随机内容池](tests/pool/README.md)。设备每天选取一个 Pack，锁定当天早晚六页，轮内不重复。展示历史保存在卡上，串口发送 `history` 可查询。普通 Flash 构建不读取内容池。

没有安装 Chrome 时，可在安装 Python 依赖后运行 `.venv/bin/python -m playwright install chromium`。也可以使用 `CALENDAR_CHROMIUM` 和 `CALENDAR_DIGIT_FONT` 指定浏览器和日期字体的路径。

仓库示例包含五组虚构电影和专辑，供检查排版与交互。可以从 `examples/preview.html` 复制一份到项目根目录的 `preview.html`，替换嵌入的内容数据和图片，再运行 `.venv/bin/python tools/build_assets.py --preview preview.html`。每次重新生成素材后，运行 `idf.py build`，再用完整的 `idf.py flash` 同步程序、分区表和素材。

新增电影、配置裁切和落字、安排早晚配对，请看[电影卡制作流程](docs/movie-card-workflow.md)。

## 专辑封面文字

封面左下角固定显示风格和年份，右上角默认显示艺人名和专辑名。如果原图已清楚印有艺人名和专辑名（如 Taylor Swift 的《reputation》），在 `preview.html` 的 `albums` 数组中给该条目添加 `"coverHasCredits": true`，即可隐藏右上角的文字和渐变。更换为无字封面时，移除该字段即可。

## 烧录

先核对板背面的型号与分辨率。目标是 **ESP32-S3-Touch-LCD-7，800×480**。在板上选择 UART1，用 Type‑C 数据线连接 UART1 口，并确认系统识别到该板对应的串口。先备份现有固件，然后运行以下命令。 [微雪板卡与接口文档](https://docs.waveshare.com/ESP32-S3-Touch-LCD-7)

```sh
idf.py -p /dev/cu.usbmodemXXXX flash
```

如果自动进入下载模式失败，保持数据线连接，按住 BOOT，点按并松开 RESET，再松开 BOOT。固件通过 UART1 输出启动日志。

从旧版升级时需要完整烧录。仅烧录应用会遗漏新的分区表和素材。正常 `flash` 会保留配网信息和照片，整片擦除会清空它们。

## 时间

首次启动从素材生成时的本地日期和时间开始计时。持续供电时，在当地时间 06:00 和 18:00 切换内容，凌晨 06:00 前归入前一晚。完全断电后从最近保存的时间继续。可以通过 UART1 串口发送 `time <Unix 时间戳>` 校时，一行一条命令，串口速率为 115200。
