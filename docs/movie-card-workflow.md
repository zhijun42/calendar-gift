# 电影卡制作流程

电影卡是 800×480 的满幅剧照。选图、核对趣闻和标注裁切焦点由人工完成。打包脚本按版式加上渐层、片名、年份、类型和趣闻并导出 JPEG。板子显示电影卡时，会在右上角叠加当期日期，例如 `15 Dec`。

## 1. 准备素材

优先挑横向剧照，接近 5∶3 的构图通常只需少量裁切。铺满屏幕时，偏窄的原图会从上下裁切，偏宽的原图会从左右裁切。人物或关键道具靠近边缘时，可以调整裁切焦点，或另选一张构图更合适的剧照。

将 [示例预览](../examples/preview.html) 复制到项目根目录的 `preview.html`。已有个人预览时，在现有文件里编辑。替换其中 `.desk-content` JSON 的 `films` 条目。`title` 填想显示的片名，书名号由模板加上。`copy` 存放核对过的完整趣闻，`source` 和 `note` 分别记录剧照和趣闻的出处。

可把 JPEG 转成 `image` 字段需要的 Data URL。Python 环境的安装步骤见 [README](../README.md#构建)。

```sh
.venv/bin/python -c 'import base64, sys; from pathlib import Path; print("data:image/jpeg;base64," + base64.b64encode(Path(sys.argv[1]).read_bytes()).decode("ascii"))' still.jpg
```

## 2. 选裁切和文字位置

在项目根目录的 `layouts.local.json` 中用片名找到该卡。`crop` 用 CSS `object-position` 指定裁切焦点，例如 `center 60%`。`genre` 可以覆盖条目里的类型，用「爱情片」之类的简短称呼。

| `positions` 值 | 文字位置 |
| --- | --- |
| `left` | 片名、年份、类型和趣闻都在左下 |
| `right` | 同一组文字放在右下 |
| `split` | 片名、年份和类型在左上，趣闻在下方 |

把真正适合该图的位置放进候选列表。只有一个合适位置就写一个。有多个位置时，脚本按片名固定挑一个，重复打包会得到同样的结果。以下配置使用仓库示例里的片名和专辑名。

```json
{
  "films": {
    "灯塔记事": {
      "crop": "center 60%",
      "genre": "剧情片",
      "positions": ["left", "split"]
    }
  },
  "lineup": [
    {"film": "灯塔记事", "album": "Signals at Dusk"},
    {"film": "玻璃车站", "album": "Between the Hills"}
  ]
}
```

`lineup` 每一项是一部电影加一张专辑，按早场、晚场交替排期。片名和专辑名要与素材数据完全一致。未指定 `lineup` 时，两份列表按索引配对，条目数须相同。换场时间由设备上的[时段与轮播](../README.md#时段与轮播)设置决定。

## 3. 打包并在板上检查

```sh
.venv/bin/python tools/build_assets.py --preview preview.html --layouts layouts.local.json
idf.py build
```

编译时会读取 `main/calendar_assets.h` 的索引，完整烧录时将对应的 `main/calendar_assets.bin` 写入独立的 `artwork` 分区。按 [README 的烧录步骤](../README.md#烧录) 更新板子，再左右滑动核对早晚两组。

- 剧照铺满屏幕，主体和面部在裁切后仍完整。
- 日期右上角、片名、年份和类型都清楚。暗部主要落在文字附近。
- 趣闻原文显示完整。较长的趣闻优先试左下或上下分置，给正文更多横向空间。
- 点电影进入专辑时，看到的是该时段配对的专辑。

## 扩充素材库

当前打包脚本通过预览页的日期按钮逐张渲染，示例页提供五个按钮。试做新卡时可以先替换一个测试槽位并更新对应的配对。批量扩充时，先让构建脚本直接按素材清单渲染，再用同一套模板打包。

应用分区为 4 MiB，日历素材分区为 8 MiB。两块各 1 MiB 的相框照片分区单独保留。内容库规模大起来后，可以把电影、专辑和配对清单打成 microSD 素材包，并为固件增加对应的读取流程。
