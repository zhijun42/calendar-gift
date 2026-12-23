# Somewhere 的 Apple 地图二维码

制卡时给每组内容选定一个地点。传入十进制度数，南纬和西经用负数。地名可选，直接传 UTF-8 原文。坐标缺失时跳过绘制，避免把未知地点标到赤道上的零经度处。

在 [somewhere_map.h](../main/somewhere_map.h) 中，`somewhere_map_url` 可以单独生成[Apple 地图地点链接](https://developer.apple.com/documentation/mapkit/unified-map-urls)。`somewhere_map_draw_qr` 在本机编码同一链接，直接写入 RGB565 画面。两个接口都不访问网络。

例如在照片解码后、提交画面前调用下面的代码。示例在 800×480 画面右下角留出 16 像素边距。显示时机和位置由页面决定，当前日历不会自动叠加二维码。

```c
#include "somewhere_map.h"

const somewhere_place_t malibu = {
    .latitude = 34.036768,
    .longitude = -118.676166,
    .name = "Malibu Pier",
};
const int side = 152;
esp_err_t result = somewhere_map_draw_qr(malibu, plate_pixels, screen_width, screen_height,
                                         screen_width - side - 16, screen_height - side - 16, side);
```

扫码打开 [Malibu Pier 混合地图](https://maps.apple.com/place?coordinate=34.036768,-118.676166&name=Malibu%20Pier&map=hybrid)。链接保留六位小数。地名为 `NULL` 或空字符串时只标坐标。

方形区域包含四周白边。若坐标无效、区域越界、尺寸不足或编码后的链接超过 213 字节，绘制函数会返回错误并保留原画面。地名较长时可以缩短名称或省略它。

## 验证

按 [README](../README.md#构建) 完成 `idf.py build` 后，在同一个 ESP-IDF 环境运行下列命令。使用独立固件构建目录时，在第一条命令附加 `-DIDF_BUILD_DIR=/绝对路径/固件构建目录`。

```sh
cmake -S tests/somewhere_map -B build-map
cmake --build build-map
ctest --test-dir build-map --output-on-failure
```

测试会用固件的编码器输出 `build-map/malibu.pgm`。配置 CMake 时如果能找到 `zbarimg`，还会解码这张图并核对完整链接。
