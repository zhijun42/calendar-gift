# Somewhere 的 Apple 地图二维码

在专辑页点「世界」进入 Somewhere，也可以通过串口发送 `somewhere`。左右滑动浏览相邻时段，轻点画面中部回到电影页。同一天的早晚卡共用早场的地点。扫码打开 Apple 地图的混合地图视图。

## 添加地点

本地素材目录 `somewhere.local/` 中的 `cards.json` 按天排列，每天包含 `morning` 和 `evening`。把坐标单独放进同目录的 `locations.json`，用早场的 `id` 作为键。这样调整排期时，地点会跟着卡片移动。下面的例子对应早场 ID `malibu-am`。

```json
{
  "malibu-am": {
    "latitude": 34.036768,
    "longitude": -118.676166,
    "name": "Malibu Pier"
  }
}
```

坐标用十进制度数，南纬和西经用负数。地名可选，直接写 UTF-8 原文。可用 `source` 记录出处，固件只读取坐标和地名。没有地点记录的卡片跳过绘码。

在项目根目录运行 `.venv/bin/python tools/build_assets.py --preview preview.html` 会自动加载 `somewhere.local/cards.json`，也可以用 `--somewhere /路径/素材目录` 指定目录。打包器从 `images/<id>.webp` 排版，给正文和日期留出空间，生成不含二维码的 JPEG 写入固件素材包。原图、`cards.json` 和 `plates/` 保持不变。改过地点后需要重新打包、编译并完整烧录。未打包 Somewhere 时，专辑页不显示「世界」入口。

## 屏幕绘制

在 [somewhere_map.h](../main/somewhere_map.h) 中，`somewhere_map_url` 可以单独生成[Apple 地图地点链接](https://developer.apple.com/documentation/mapkit/unified-map-urls)。`somewhere_map_draw_qr` 在本机编码同一链接，直接写入 RGB565 画面。两个接口都不访问网络。

[日历固件](../main/calendar.c) 每次打开 Somewhere 时，在照片解码后、提交画面前叠加日期和二维码。二维码连同白边占 86×86 像素，距离屏幕右侧和底部各 16 像素。下面是单独调用绘制接口的示例。

```c
#include "somewhere_map.h"

const somewhere_place_t malibu = {
    .latitude = 34.036768,
    .longitude = -118.676166,
    .name = "Malibu Pier",
};
const int side = 86;
esp_err_t result = somewhere_map_draw_qr(malibu, plate_pixels, screen_width, screen_height,
                                         screen_width - side - 16, screen_height - side - 16, side);
```

扫码打开 [Malibu Pier 混合地图](https://maps.apple.com/place?coordinate=34.036768,-118.676166&name=Malibu%20Pier&map=hybrid)。链接保留六位小数。地名为 `NULL` 或空字符串时只标坐标。

二维码四周按[四个模块宽的静区](https://www.qrcode.com/en/howto/code.html)留白，隔开照片纹理。小尺寸下将每条网格边界对齐到最近的像素，让二维码充分利用白边之内的空间。若坐标无效、区域越界、尺寸不足或编码后的链接超过 213 字节，绘制函数会返回错误并保留原画面。地名较长时可以缩短名称或省略它。

## 验证

按 [README](../README.md#构建) 完成 `idf.py build` 后，在同一个 ESP-IDF 环境运行下列命令。使用独立固件构建目录时，在第一条命令附加 `-DIDF_BUILD_DIR=/绝对路径/固件构建目录`。

```sh
cmake -S tests/somewhere_map -B build-map
cmake --build build-map
ctest --test-dir build-map --output-on-failure
```

测试会用固件的编码器输出 `build-map/malibu.pgm`（152 像素）和 `build-map/screen.pgm`（实际屏幕上的二维码尺寸）。配置 CMake 时如果能找到 `zbarimg`，还会分别解码这两张图并核对完整链接。
