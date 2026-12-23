# 桌面日历 Calendar Gift

给微雪 ESP32-S3-Touch-LCD-7 制作的 800×480 横屏桌面日历。电影页显示剧照和幕后趣闻。专辑页显示封面、艺人照片四宫格、风格、年份和可上下滑动的曲目。底部可以切换日期和六种专辑背景。

## 构建

需要 ESP-IDF 5.5、Python 3 和 Chromium。在 macOS 上，素材脚本可直接使用安装在「应用程序」里的 Google Chrome，以及系统的 Georgia 和宋体字体。

```sh
python3 -m venv .venv
.venv/bin/python -m pip install -r tools/requirements.txt
.venv/bin/python tools/build_assets.py --preview examples/preview.html
```

激活 ESP-IDF 环境后编译固件。

```sh
idf.py build
```

没有安装 Chrome 时，可在安装 Python 依赖后运行 `.venv/bin/python -m playwright install chromium`。也可以使用 `CALENDAR_CHROMIUM`、`CALENDAR_DIGIT_FONT` 和 `CALENDAR_CJK_FONT` 指定浏览器、数字字体和中文字体的路径。

仓库示例包含五组虚构电影和专辑，供检查排版与交互。可以从 `examples/preview.html` 复制一份到项目根目录的 `preview.html`，替换嵌入的内容数据和图片，再运行 `.venv/bin/python tools/build_assets.py --preview preview.html`。每次重新生成素材后，运行 `idf.py build` 将它们编入固件。

## 烧录

先核对板背面的型号与分辨率。目标是 **ESP32-S3-Touch-LCD-7，800×480**。在板上选择 UART1，用 Type‑C 数据线连接 UART1 口，并确认系统识别到该板对应的串口。先备份现有固件，然后运行以下命令。 [微雪板卡与接口文档](https://docs.waveshare.com/ESP32-S3-Touch-LCD-7)

```sh
idf.py -p /dev/cu.usbmodemXXXX flash
```

如果自动进入下载模式失败，保持数据线连接，按住 BOOT，点按并松开 RESET，再松开 BOOT。固件通过 UART1 输出启动日志。

## 时间

首次启动从素材生成时的本地日期和时间开始计时。持续供电时按当地日期切换内容，完全断电后从最近保存的时间继续。可以通过 UART1 串口发送 `time <Unix 时间戳>` 校时，一行一条命令，串口速率为 115200。
