import argparse
from datetime import datetime
from io import BytesIO
from pathlib import Path
import os

from PIL import Image, ImageDraw, ImageFont
from playwright.sync_api import sync_playwright


ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "main"
MAC_CHROME = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
MAC_FONTS = Path("/System/Library/Fonts/Supplemental")
SCREEN = (800, 480)
PALETTES = {
    "ivory": "暖白",
    "blue": "灰蓝",
    "ink": "墨灰",
    "speckles": "细斑点",
    "clouds": "薄云",
    "sea": "远海",
}

FIRMWARE_STYLE = """
#desk-calendar-samples {width:800px}
#desk-calendar-samples .desk-mat {padding:0}
#desk-calendar-samples .desk-screen {margin:0; width:800px; height:480px}
#desk-calendar-samples .desk-film, #desk-calendar-samples .desk-album {
  border:0; border-radius:0; box-shadow:none;
}
#desk-calendar-samples .desk-album::before {
  mask-image:linear-gradient(90deg,#000 0% 45%,transparent 57%);
}
#desk-calendar-samples .desk-film-note {gap:24px}
#desk-calendar-samples .desk-date-row {height:78px}
#desk-calendar-samples .desk-film-date {padding-bottom:15px}
#desk-calendar-samples .desk-film-prose {line-height:1.48}
#desk-calendar-samples .desk-tracks {scrollbar-width:none}
#desk-calendar-samples .lcd-controls {
  position:absolute;left:0;right:0;top:428px;height:52px;
  color:var(--record-ink);font-size:15px;font-weight:600;
}
#desk-calendar-samples .lcd-controls span {
  position:absolute; top:4px; height:40px; width:88px; display:grid; place-items:center;
  border:1px solid currentColor; border-color:color-mix(in srgb,currentColor 22%,transparent);
  border-radius:5px;
}
#desk-calendar-samples .lcd-controls span.selected {
  background:color-mix(in srgb,currentColor 10%,transparent);
}
"""

CONTROL_LABELS = [(26, "电影"), (120, "专辑"), (486, "背景"), (581, "‹ 上一天"), (676, "下一天 ›")]


def jpeg_bytes(png, dimensions):
    with Image.open(BytesIO(png)) as image:
        assert image.size == dimensions, (image.size, dimensions)
        result = BytesIO()
        image.convert("RGB").save(result, "JPEG", quality=88, subsampling=0, optimize=True)
        return result.getvalue()


class AssetPack:
    def __init__(self):
        self.content = bytearray()

    def add(self, data, width, height):
        offset = len(self.content)
        self.content.extend(data)
        return f"{{{offset}, {len(data)}, {width}, {height}}}"

    def add_jpeg(self, png, width, height):
        return self.add(jpeg_bytes(png, (width, height)), width, height)


def add_controls(page, movie, palette):
    page.evaluate(
        """({controls,movie,palette}) => {
          const screen = document.querySelector('.desk-screen');
          screen.querySelector('.lcd-controls')?.remove();
          const bar = document.createElement('div');
          bar.className = 'lcd-controls';
          if (movie) bar.style.color = '#302822';
          controls.forEach(([left,label], index) => {
            if (index === 2 && movie) return;
            const option = document.createElement('span');
            option.style.left = left+'px';
            option.textContent = index === 2 ? palette : label;
            if (index === (movie ? 0 : 1)) option.className = 'selected';
            bar.append(option);
          });
          screen.append(bar);
        }""",
        {"controls": CONTROL_LABELS, "movie": movie, "palette": palette},
    )


def await_images(page):
    page.evaluate(
        """async () => {
          await document.fonts.ready;
          await Promise.all([...document.querySelectorAll('.desk-screen img')]
            .filter(img => img.offsetWidth > 0).map(img => img.decode()));
        }"""
    )


def render_film(page, assets, day):
    page.locator('[data-day="%d"]' % day).click()
    add_controls(page, True, "")
    await_images(page)
    origin = page.evaluate(
        """() => {
          const screen = document.querySelector('.desk-screen').getBoundingClientRect();
          const film = document.querySelector('.desk-film');
          const row = film.querySelector('.desk-date-row');
          const bounds = row.getBoundingClientRect();
          row.style.visibility = 'hidden';
          return [Math.round(bounds.x-screen.x), Math.round(bounds.y-screen.y)];
        }"""
    )
    page.evaluate("window.scrollTo(0,0)")
    blob = page.locator(".desk-screen").screenshot()
    page.locator(".desk-date-row").evaluate("row => row.style.visibility = ''")
    return f"{{{assets.add_jpeg(blob, *SCREEN)}, {origin[0]}, {origin[1]}}}"


def render_album(page, assets, day, palette):
    page.locator('[data-day="%d"]' % day).click()
    page.locator(f'button[data-palette="{palette}"]').click()
    add_controls(page, False, PALETTES[palette])
    await_images(page)
    metrics = page.evaluate(
        """() => {
          const screen = document.querySelector('.desk-screen');
          const bounds = screen.getBoundingClientRect();
          const list = screen.querySelector('.desk-tracks');
          const loc = list.getBoundingClientRect();
          const x = Math.ceil(loc.left - bounds.left);
          const y = Math.ceil(loc.top - bounds.top);
          const width = Math.floor(loc.right - bounds.left) - x;
          const height = Math.floor(loc.bottom - bounds.top) - y;
          const clone = list.cloneNode(true);
          clone.id = 'firmware-track-strip';
          Object.assign(clone.style, { position:'absolute', inset:'480px auto auto 0',
            width:width+'px', height:'auto', minHeight:height+'px', overflow:'visible',
            background:'var(--record-bg)', color:'var(--record-ink)' });
          screen.append(clone);
          list.style.visibility = 'hidden';
          return { x,y,width,height, stripHeight:Math.ceil(clone.getBoundingClientRect().height) };
        }"""
    )
    assert metrics["width"] > 200 and metrics["height"] > 250, metrics
    assert metrics["y"] + metrics["height"] <= 428, metrics
    page.evaluate("window.scrollTo(0,0)")
    cover = assets.add_jpeg(page.locator(".desk-screen").screenshot(), *SCREEN)
    strip_bytes = page.locator("#firmware-track-strip").screenshot()
    strip = assets.add_jpeg(strip_bytes, metrics["width"], metrics["stripHeight"])
    page.evaluate(
        """() => {
          document.querySelector('#firmware-track-strip').remove();
          document.querySelector('.desk-tracks').style.visibility = '';
          window.scrollTo(0,0);
        }"""
    )
    return f"{{{cover}, {strip}, {metrics['x']}, {metrics['y']}, {metrics['height']}}}"


def font_masks(assets, values, path, points, width, height):
    font = ImageFont.truetype(path, points)
    glyphs = []
    for text in values:
        mask = Image.new("L", (width, height))
        draw = ImageDraw.Draw(mask)
        left, top, right, bottom = draw.textbbox((0, 0), text, font=font)
        assert right - left <= width and bottom - top <= height, (text, right, bottom)
        draw.text((-left, -top + 1), text, font=font, fill=255)
        glyphs.append(assets.add(mask.tobytes(), width, height))
    return glyphs


def write_table(handle, name, kind, values):
    handle.write(f"static const {kind} {name}[] = {{\n    " + ",\n    ".join(values) + ",\n};\n")


def main():
    parser = argparse.ArgumentParser(description="Render the desk calendar preview into firmware assets.")
    parser.add_argument("--preview", type=Path, help="Path to a local preview HTML fragment.")
    args = parser.parse_args()
    local_preview = ROOT / "preview.html"
    preview = args.preview or (local_preview if local_preview.is_file() else ROOT / "examples" / "preview.html")
    chromium = os.environ.get("CALENDAR_CHROMIUM") or (str(MAC_CHROME) if MAC_CHROME.is_file() else None)

    assets = AssetPack()
    films = []
    albums = []
    fragment = preview.read_text(encoding="utf-8")
    with sync_playwright() as playwright:
        chrome = playwright.chromium.launch(headless=True, executable_path=chromium)
        page = chrome.new_page(
            viewport={"width": 1024, "height": 1140}, device_scale_factor=1, color_scheme="light"
        )
        page.set_content(
            f"<html lang='zh-CN'><body style='margin:0'>{fragment}"
            f"<style>{FIRMWARE_STYLE}</style></body></html>"
        )
        page.locator('[data-mode="films"]').click()
        for day in range(5):
            films.append(render_film(page, assets, day))
        print("Rendered five movie cards", flush=True)
        page.locator('[data-mode="albums"]').click()
        for day in range(5):
            for palette in PALETTES:
                albums.append(render_album(page, assets, day, palette))
            print(f"Rendered album {day + 1}/5 with six palettes", flush=True)
        chrome.close()

    digits = font_masks(
        assets, (str(day) for day in range(1, 32)),
        os.environ.get("CALENDAR_DIGIT_FONT", str(MAC_FONTS / "Georgia.ttf")), 77, 112, 85,
    )
    cjk = os.environ.get("CALENDAR_CJK_FONT", str(MAC_FONTS / "Songti.ttc"))
    months = font_masks(
        assets, "一月 二月 三月 四月 五月 六月 七月 八月 九月 十月 十一月 十二月".split(),
        cjk, 17, 64, 21,
    )
    weekdays = font_masks(
        assets, (f"星期{day}" for day in "日一二三四五六"), cjk, 17, 64, 21
    )
    now = datetime.now().astimezone()
    with (MAIN / "calendar_assets.h").open("w") as header:
        header.write(
            "#pragma once\n#include <stdint.h>\n"
            "typedef struct { uint32_t offset, bytes; uint16_t width, height; } image_asset_t;\n"
            "typedef struct { image_asset_t plate; uint16_t date_x, date_y; } film_asset_t;\n"
            "typedef struct { image_asset_t plate, tracks; uint16_t x, y, view_height; } album_asset_t;\n"
            f"enum {{ calendar_sample_count = 5, calendar_palette_count = {len(PALETTES)} }};\n"
            f"#define CALENDAR_BUILD_EPOCH INT64_C({int(now.timestamp())})\n"
            f"#define CALENDAR_UTC_OFFSET_SECONDS {int(now.utcoffset().total_seconds())}\n"
        )
        write_table(header, "calendar_films", "film_asset_t", films)
        write_table(header, "calendar_albums", "album_asset_t", albums)
        write_table(header, "calendar_date_digits", "image_asset_t", digits)
        write_table(header, "calendar_date_months", "image_asset_t", months)
        write_table(header, "calendar_date_weekdays", "image_asset_t", weekdays)
    (MAIN / "calendar_assets.bin").write_bytes(assets.content)
    print(f"Packed {len(assets.content):,} bytes for 35 screen layouts")


if __name__ == "__main__":
    main()
