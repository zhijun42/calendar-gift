import argparse
import base64
from datetime import datetime
from io import BytesIO
import json
import math
from pathlib import Path
import os
import random

from PIL import Image, ImageDraw, ImageFont
from playwright.sync_api import sync_playwright


ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "main"
MAC_CHROME = Path("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome")
MAC_FONTS = Path("/System/Library/Fonts/Supplemental")
MAC_AVENIR = MAC_FONTS.parent / "Avenir Next.ttc"
SCREEN = (800, 480)
MAP_SIDE = 86
MAP_MARGIN = 16

FIRMWARE_STYLE = """
#desk-calendar-samples {width:800px}
#desk-calendar-samples .desk-mat {padding:0}
#desk-calendar-samples .desk-screen {margin:0; width:800px; height:480px}
#desk-calendar-samples .desk-film, #desk-calendar-samples .desk-album {
  border:0; border-radius:0; box-shadow:none;
}
#desk-calendar-samples .desk-tracks {scrollbar-width:none}
"""

FILM_PLACEMENTS = ("left", "split", "right")


def read_lineup(settings, films, albums):
    if "lineup" not in settings:
        return list(zip(range(len(films)), range(len(albums)), strict=True))
    film_indices = {film["title"]: index for index, film in enumerate(films)}
    album_indices = {album["title"]: index for index, album in enumerate(albums)}
    lineup = [(film_indices[slot["film"]], album_indices[slot["album"]]) for slot in settings["lineup"]]
    if len(lineup) < 2:
        raise ValueError("The lineup needs at least two film and album pairs.")
    return lineup


def film_presentation(film, index, settings):
    title = film["title"]
    choices = settings.get(title, {})
    genre = str(choices.get("genre") or film["genre"].split("/")[0].strip())
    if not genre.endswith(("片", "动画")):
        genre += "片"
    placements = choices.get("positions", [FILM_PLACEMENTS[index % len(FILM_PLACEMENTS)]])
    if not placements or any(item not in FILM_PLACEMENTS for item in placements):
        raise ValueError(f"Invalid text placements for {title}: {placements}")
    return {
        "title": f"《{title.strip('《》')}》",
        "detail": f"{film['year']} · {genre}",
        "note": film["copy"],
        "image": film["image"],
        "placement": random.Random(title).choice(placements),
        "crop": choices.get("crop", film.get("position", "center")),
    }


def jpeg_bytes(png, dimensions, crop=None):
    with Image.open(BytesIO(png)) as image:
        if crop:
            image = image.crop(crop)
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

    def add_jpeg(self, png, width, height, crop=None):
        return self.add(jpeg_bytes(png, (width, height), crop), width, height)


def album_touch_regions(page, has_somewhere):
    return page.locator(".desk-screen").evaluate(
        """(screen, hasSomewhere) => {
          if (hasSomewhere) {
            const controls = screen.querySelector('.desk-modes');
            const button = document.createElement('button');
            button.textContent = '世界';
            button.className = 'somewhere';
            controls.append(button);
          }
          const origin = screen.getBoundingClientRect();
          function bounds(selector) {
            const box = screen.querySelector(selector).getBoundingClientRect();
            return [box.left - origin.left, box.top - origin.top,
                    box.right - origin.left, box.bottom - origin.top].map(Math.round);
          }
          const regions = {
            album_cover: bounds('.desk-cover-art'),
            album_nav: bounds('.desk-modes'),
            film_button: bounds('[data-mode="films"]')
          };
          if (hasSomewhere) regions.somewhere_button = bounds('.somewhere');
          return regions;
        }""",
        has_somewhere,
    )


def await_images(page):
    page.evaluate(
        """async () => {
          await document.fonts.ready;
          await Promise.all([...document.querySelectorAll('.desk-screen img')]
            .filter(img => img.offsetWidth > 0).map(img => img.decode()));
        }"""
    )


def render_film(page, assets, day, presentation):
    page.locator('[data-day="%d"]' % day).click()
    page.evaluate(
        """presentation => {
          const page = document.querySelector('.desk-film');
          const card = document.querySelector('#lcd-film-card').content.firstElementChild.cloneNode(true);
          card.dataset.placement = presentation.placement;
          card.style.setProperty('--lcd-film-crop', presentation.crop);
          card.querySelector('img').src = presentation.image;
          card.querySelector('h2').textContent = presentation.title;
          card.querySelector('.lcd-film-title p').textContent = presentation.detail;
          card.querySelector('.lcd-film-note').textContent = presentation.note;
          page.querySelector('.lcd-film-card')?.remove();
          page.append(card);
        }""",
        presentation,
    )
    await_images(page)
    bounds = page.locator(".lcd-film-card").evaluate(
        """card => {
          const picture = card.getBoundingClientRect();
          return [...card.querySelectorAll('.lcd-film-title,.lcd-film-note')].map(node => {
            const box = node.getBoundingClientRect();
            return { left:box.left-picture.left, top:box.top-picture.top, right:box.right-picture.left,
              bottom:box.bottom-picture.top };
          });
        }"""
    )
    title, note = bounds
    assert title["bottom"] <= note["top"] and note["bottom"] < (SCREEN[1] - 15), bounds
    page.evaluate("window.scrollTo(0,0)")
    blob = page.locator(".desk-screen").screenshot()
    return assets.add_jpeg(blob, *SCREEN)


def render_album_nav(page, assets, regions):
    # LCDP v1 embeds the old controls. Align the replacement to the same JPEG blocks as the full page.
    left, top, right, bottom = regions["album_nav"]
    left, top = left // 8 * 8, top // 8 * 8
    right, bottom = (right + 7) // 8 * 8, (bottom + 7) // 8 * 8
    regions["album_nav"] = [left, top, right, bottom]
    screen = page.locator(".desk-screen").screenshot()
    return assets.add_jpeg(screen, right - left, bottom - top, crop=regions["album_nav"])


def render_album(page, assets, day):
    page.locator('[data-day="%d"]' % day).click()
    await_images(page)
    metrics = page.evaluate(
        """() => {
          const screen = document.querySelector('.desk-screen');
          const bounds = screen.getBoundingClientRect();
          const list = screen.querySelector('.desk-tracks');
          const loc = list.getBoundingClientRect();
          const rowHeight = list.querySelector('li').getBoundingClientRect().height;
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
          const controls = screen.querySelector('.desk-modes').getBoundingClientRect();
          return { x,y,width,height,rowHeight, controlsTop:controls.top - bounds.top,
            stripHeight:Math.ceil(clone.getBoundingClientRect().height) };
        }"""
    )
    assert metrics["width"] > 200 and metrics["height"] >= 5 * metrics["rowHeight"] > 0, metrics
    assert metrics["y"] + metrics["height"] <= metrics["controlsTop"], metrics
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


def location_literal(location):
    if location is None:
        return "NULL"
    latitude = location["latitude"]
    longitude = location["longitude"]
    for value, limit in ((latitude, 90), (longitude, 180)):
        if type(value) not in (int, float) or not math.isfinite(value) or abs(value) > limit:
            raise ValueError(f"Expected a coordinate between {-limit} and {limit}")
    name = location.get("name", "")
    if not isinstance(name, str) or not name.isprintable():
        raise ValueError("Expected a printable place name")
    return f'&(const somewhere_place_t){{{latitude:.6f}, {longitude:.6f}, {json.dumps(name, ensure_ascii=False)}}}'


def render_somewhere(page, assets, directory):
    if directory is None:
        return []
    days = json.loads((directory / "cards.json").read_text(encoding="utf-8"))
    location_file = directory / "locations.json"
    locations = json.loads(location_file.read_text(encoding="utf-8")) if location_file.exists() else {}
    page.set_content((Path(__file__).parent / "somewhere-card.html").read_text(encoding="utf-8"))

    def image_url(card):
        data = (directory / "images" / (card["id"] + ".webp")).read_bytes()
        return "data:image/webp;base64," + base64.b64encode(data).decode("ascii")

    rows = []
    for day in days:
        morning = day["morning"]
        location = locations.get(morning["id"])
        place = location_literal(location)
        plates = []
        for card in (morning, day["evening"]):
            is_cover = card["layout"] == "cover"
            page.evaluate("args => render(args)", {
                "card": card,
                "scene": image_url(morning if is_cover else card),
                "cover": image_url(card) if is_cover else None,
                "mapInset": MAP_SIDE + 2 * MAP_MARGIN if location else 0,
            })
            plates.append(assets.add_jpeg(page.locator("article").screenshot(), *SCREEN))
        rows.append(f"{{{plates[0]}, {plates[1]}, {place}}}")
    print(f"Rendered {len(rows)} Somewhere pairs", flush=True)
    return rows


def render_frame_ui(page, assets, regions):
    page.set_content((Path(__file__).parent / "frame-ui.html").read_text(encoding="utf-8"))
    page.evaluate("document.fonts.ready")
    images = {}
    for mode in ("calendar", "photo", "empty"):
        page.evaluate("mode => render(mode)", mode)
        panel = page.locator(".menu")
        height = int(panel.bounding_box()["height"])
        images[mode] = assets.add_jpeg(panel.screenshot(), SCREEN[0], height)
        controls = {"calendar": ".calendar", "photo": ".photo", "wifi": ".setup"}
        for name, selector in controls.items():
            box = panel.locator(selector).bounding_box()
            left = round(box["x"])
            top = round(box["y"] - panel.bounding_box()["y"]) + SCREEN[1] - height
            bounds = [left, top, left + round(box["width"]), top + round(box["height"])]
            assert regions.setdefault("ui_" + name + "_region", bounds) == bounds
    return images


def wifi_glyphs(assets):
    # SSIDs are unknown at build time. Keep fixed-width CJK masks in the mapped artwork partition.
    path = os.environ.get("CALENDAR_CJK_FONT")
    font = ImageFont.truetype(path or "/System/Library/Fonts/STHeiti Medium.ttc", 20, index=0 if path else 1)
    offset = len(assets.content)
    levels = bytes(i >> 6 for i in range(256))
    for code in range(0x4e00, 0xa000):
        mask = Image.new("L", (20, 20))
        ImageDraw.Draw(mask).text((10, 9), chr(code), anchor="mm", font=font, fill=255)
        pixels = iter(mask.tobytes().translate(levels))
        assets.content.extend((a << 6) | (b << 4) | (c << 2) | d for a, b, c, d in zip(*[pixels] * 4))
    return offset


def font_masks(assets, values, path, points, index):
    font = ImageFont.truetype(path, points, index=index)
    glyphs = []
    for text in values:
        left, top, right, bottom = font.getbbox(text)
        width, height = right - left, bottom - top
        mask = Image.new("L", (width, height))
        ImageDraw.Draw(mask).text((-left, -top), text, font=font, fill=255)
        glyphs.append(assets.add(mask.tobytes(), width, height))
    return glyphs


def write_table(handle, name, kind, values):
    handle.write(f"static const {kind} {name}[] = {{\n    " + ",\n    ".join(values) + ",\n};\n")


def main():
    parser = argparse.ArgumentParser(description="Render the desk calendar preview into firmware assets.")
    parser.add_argument("--preview", type=Path, help="Path to a local preview HTML fragment.")
    parser.add_argument("--layouts", type=Path, help="Optional local crop, placement and schedule JSON.")
    parser.add_argument("--somewhere", type=Path, help="Somewhere directory with cards.json, images and optional locations.json.")
    args = parser.parse_args()
    local_preview = ROOT / "preview.html"
    preview = args.preview or (local_preview if local_preview.is_file() else ROOT / "examples" / "preview.html")
    local_layouts = ROOT / "layouts.local.json"
    layout_file = args.layouts or (
        local_layouts if preview.resolve() == local_preview and local_layouts.is_file() else None
    )
    settings = json.loads(layout_file.read_text(encoding="utf-8")) if layout_file else {}
    somewhere_dir = args.somewhere
    if somewhere_dir is None and preview.resolve() == local_preview and (ROOT / "somewhere.local/cards.json").is_file():
        somewhere_dir = ROOT / "somewhere.local"
    chromium = os.environ.get("CALENDAR_CHROMIUM") or (str(MAC_CHROME) if MAC_CHROME.is_file() else None)

    assets = AssetPack()
    films = []
    albums = []
    fragment = preview.read_text(encoding="utf-8")
    film_template = (Path(__file__).parent / "film-card.html").read_text(encoding="utf-8")
    with sync_playwright() as playwright:
        chrome = playwright.chromium.launch(headless=True, executable_path=chromium)
        page = chrome.new_page(
            viewport={"width": 1024, "height": 1140}, device_scale_factor=1, color_scheme="light"
        )
        somewhere = render_somewhere(page, assets, somewhere_dir)
        page.set_content(
            f"<html lang='zh-CN'><body style='margin:0'>{fragment}{film_template}"
            f"<style>{FIRMWARE_STYLE}</style></body></html>"
        )
        catalog = json.loads(page.locator(".desk-content").text_content())
        lineup = read_lineup(settings, catalog["films"], catalog["albums"])
        assert max(len(catalog["films"]), len(catalog["albums"])) <= page.locator("[data-day]").count()
        page.locator('[data-mode="films"]').click()
        for index, entry in enumerate(catalog["films"]):
            design = film_presentation(entry, index, settings.get("films", {}))
            films.append(render_film(page, assets, index, design))
            print(f"Rendered {design['title']}: {design['placement']}", flush=True)
        page.locator('[data-mode="albums"]').click()
        await_images(page)
        regions = album_touch_regions(page, bool(somewhere))
        for day in range(len(catalog["albums"])):
            albums.append(render_album(page, assets, day))
            print(f"Rendered album {day + 1}/{len(catalog['albums'])}", flush=True)
        nav = render_album_nav(page, assets, regions)
        ui = render_frame_ui(page, assets, regions)
        ui["album_nav"] = nav
        chrome.close()

    date_font = os.environ.get("CALENDAR_DIGIT_FONT", str(MAC_AVENIR if MAC_AVENIR.is_file() else MAC_FONTS / "Georgia.ttf"))
    date_font_index = 5 if Path(date_font) == MAC_AVENIR else 0
    digits = font_masks(assets, (str(day) for day in range(1, 32)), date_font, 73, date_font_index)
    months = font_masks(assets, "Jan Feb Mar Apr May Jun Jul Aug Sep Oct Nov Dec".split(), date_font, 25, date_font_index)
    glyph_offset = wifi_glyphs(assets)
    if len(assets.content) > 8 * 1024 * 1024:
        raise ValueError("The artwork and Wi-Fi font exceed the 8 MiB artwork partition.")
    now = datetime.now().astimezone()
    with (MAIN / "calendar_assets.h").open("w") as header:
        header.write(
            '#pragma once\n#include <stddef.h>\n#include <stdint.h>\n#include "somewhere_place.h"\n'
            f"#define WIFI_GLYPH_OFFSET {glyph_offset}\n"
            f"#define SOMEWHERE_DAY_COUNT {len(somewhere)}\n"
            f"#define SOMEWHERE_MAP_SIDE {MAP_SIDE}\n"
            f"#define SOMEWHERE_MAP_MARGIN {MAP_MARGIN}\n"
            "typedef struct { uint32_t offset, bytes; uint16_t width, height; } image_asset_t;\n"
            "typedef struct { image_asset_t morning, evening; const somewhere_place_t *place; } somewhere_day_t;\n"
            "typedef struct { image_asset_t plate, tracks; uint16_t x, y, view_height; } album_asset_t;\n"
            "typedef struct { uint16_t left, top, right, bottom; } touch_region_t;\n"
            "typedef struct { unsigned film, album; } lineup_entry_t;\n"
            f"enum {{ calendar_lineup_count = {len(lineup)} }};\n"
            f"#define CALENDAR_BUILD_EPOCH INT64_C({int(now.timestamp())})\n"
            f"#define CALENDAR_UTC_OFFSET_SECONDS {int(now.utcoffset().total_seconds())}\n"
        )
        for name, (left, top, right, bottom) in regions.items():
            assert 0 <= left < right <= SCREEN[0] and 0 <= top < bottom <= SCREEN[1], name
            header.write(f"static const touch_region_t {name} = {{{left}, {top}, {right}, {bottom}}};\n")
        for name, image in ui.items():
            header.write(f"static const image_asset_t ui_{name} = {image};\n")
        if somewhere:
            write_table(header, "somewhere_days", "somewhere_day_t", somewhere)
        write_table(header, "calendar_films", "image_asset_t", films)
        write_table(header, "calendar_albums", "album_asset_t", albums)
        write_table(header, "calendar_lineup", "lineup_entry_t", [f"{{{film}, {album}}}" for film, album in lineup])
        write_table(header, "calendar_date_digits", "image_asset_t", digits)
        write_table(header, "calendar_date_months", "image_asset_t", months)
    (MAIN / "calendar_assets.bin").write_bytes(assets.content)
    print(f"Packed {len(assets.content):,} bytes for {len(films) + len(albums) + 2 * len(somewhere)} screen layouts and {len(lineup)} film/album pairs")


if __name__ == "__main__":
    main()
