# Copyright (c) 2026 BingAlpha. SPDX-License-Identifier: MIT
"""Build the Centweave CC0 factory theme archives using Pillow.

Pass the assets directory from Memos Plus example/stylepacks/skeuomorphism.
Source textures and the generated preview art are credited inside each archive.
"""

import argparse
import colorsys
import math
import random
from hashlib import sha256
from io import BytesIO
import json
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

from PIL import Image, ImageColor, ImageDraw, ImageFilter, ImageOps

ROOT = Path(__file__).resolve().parents[1]
CC0 = "https://creativecommons.org/publicdomain/zero/1.0/"
SKEUO_REFERENCE = "https://github.com/3035936740/memos-plus/tree/main/example/stylepacks/skeuomorphism"
AERO_REFERENCE = "https://github.com/3035936740/memos-plus"
SKEUO_CREDITS = (
    "Dark Wood | https://polyhaven.com/a/dark_wood | Dimitrios Savva (photography), "
    "Rico Cilliers (tiling), Dario Barresi (baking) | CC0-1.0\n"
    "Leather White | https://polyhaven.com/a/leather_white | Rob Tuytel | CC0-1.0\n"
    "Brushed aluminium and prepared WebP inputs | Memos Plus skeuomorphism pack | CC0-1.0\n"
    "Centweave converted, resized and toned the input images for the DAW surfaces.\n"
    "Centweave covers and brass highlights | original procedural artwork | CC0-1.0\n"
)
AERO_CREDITS = (
    "Centweave sky, clouds, hills, sun rays, water reflections, bubbles, glass highlights and cover | original procedural artwork | CC0-1.0\n"
    "Visual reference: Frutiger Aero in Memos Plus. All image assets are drawn by this generator.\n"
)


def gradient(size, stops):
    """Vertical multi-stop gradient with RGB or RGBA endpoints."""
    width, height = size
    colors = [ImageColor.getrgb(color) for color in stops]
    rows = []
    for y in range(height):
        step = y * (len(colors) - 1) / max(1, height - 1)
        pos = min(int(step), len(colors) - 2)
        weight = step - pos
        rows.append(tuple(round(a + (b - a) * weight) for a, b in zip(colors[pos], colors[pos + 1])))
    strip = Image.new("RGBA" if len(rows[0]) == 4 else "RGB", (1, height))
    strip.putdata(rows)
    return strip.resize((width, height), Image.Resampling.NEAREST)


def photograph(path, size, black, white):
    with Image.open(path) as image:
        grain = ImageOps.fit(ImageOps.grayscale(image), size, Image.Resampling.LANCZOS)
    return ImageOps.colorize(ImageOps.autocontrast(grain, cutoff=1), black, white)


def soap_bubble(size=160):
    """Draw a translucent soap film with a rainbow rim and soft reflections."""
    image = Image.new("RGBA", (size, size))
    pixels = image.load()
    radius = (size - 4) / 2

    for y in range(size):
        v = (y + .5 - size / 2) / radius
        for x in range(size):
            u = (x + .5 - size / 2) / radius
            distance = math.hypot(u, v)
            if distance >= 1:
                continue
            angle = math.atan2(v, u)
            rim = math.exp(-((distance - .952) / .033)**2)
            inner = math.exp(-((distance - .845) / .105)**2)
            reflection = math.exp(-(((u + .28) / .25)**2 + ((v + .58 + u * .34) / .12)**2))
            glint = math.exp(-(((u - .47) / .15)**2 + ((v - .50) / .083)**2))
            hue = (.61 + angle / (2 * math.pi) + .13 * math.sin(2 * angle + 8 * distance)) % 1
            shine = min(1, .19 + .68 * reflection + .42 * glint +
                        .44 * rim * max(0, math.cos(angle + 2.36)))
            rgb = colorsys.hsv_to_rgb(hue, .64 * (1 - shine), 1)
            edge = min(1, (1 - distance) * radius)
            opacity = edge * min(.97, .014 + .60 * rim + .22 * inner + .72 * reflection + .40 * glint)
            pixels[x, y] = tuple(round(c * 255) for c in (*rgb, opacity))
    return image


def blurred_light(mask, color, radius):
    layer = Image.new("RGBA", mask.size, color)
    layer.putalpha(mask.filter(ImageFilter.GaussianBlur(radius)))
    return layer


def sky_light(size):
    width, height = size
    sun = (.84 * width, .09 * height)
    rays = Image.new("L", size)
    paint = ImageDraw.Draw(rays)
    reach = 1.35 * max(size)
    for angle, spread, intensity in ((.22, .08, 15), (.52, .11, 28), (.81, .05, 23),
                                      (1.07, .15, 38), (1.43, .08, 30), (1.71, .10, 27),
                                      (2.03, .12, 25), (2.39, .07, 28), (2.69, .11, 34),
                                      (2.98, .06, 18)):
        endpoints = [
            (sun[0] + math.cos(edge) * reach, sun[1] + math.sin(edge) * reach)
            for edge in (angle - spread, angle + spread)
        ]
        paint.polygon((sun, *endpoints), fill=intensity)
    layer = blurred_light(rays, "#F5F9FF", max(1, height / 140))
    for diameter, opacity in ((.52, 57), (.20, 97), (.062, 193)):
        glow = Image.new("L", size)
        radius = width * diameter / 2
        ImageDraw.Draw(glow).ellipse((sun[0] - radius, sun[1] - radius, sun[0] + radius, sun[1] + radius),
                                    fill=opacity)
        layer.alpha_composite(blurred_light(glow, "#FFF9E4", radius * .41))
    return layer


def cloud_bands(size):
    width, height = size
    clouds = Image.new("RGBA", size)
    for x, y, length, depth, strength in ((.20, .35, .42, .104, 143), (.48, .58, .60, .075, 91),
                                         (.68, .30, .38, .067, 92), (.12, .67, .30, .114, 93)):
        cloud = Image.new("L", size)
        paint = ImageDraw.Draw(cloud)
        for offset, top, span, tall in ((-.27, .27, .43, .40), (-.11, -.05, .48, .83),
                                       (.07, -.16, .45, .88), (.23, .19, .55, .47)):
            cx = (x + offset * length) * width
            cy = (y + top * depth) * height
            half_width = span * length * width / 2
            half_height = tall * depth * height / 2
            paint.ellipse((cx - half_width, cy - half_height, cx + half_width, cy + half_height),
                          fill=strength)
        clouds.alpha_composite(blurred_light(cloud, "#ECF5FF", height * .019))
    return clouds


def lake_reflections(size):
    width, height = size
    water = gradient(size, ("#BFD8F200", "#9EC2E60B", "#7AA6D035", "#4E7FB28E", "#81A8D2D9"))
    sheen = Image.new("L", size)
    paint = ImageDraw.Draw(sheen)
    for x, y, spread, depth, opacity in ((.78, .71, .15, .025, 40), (.66, .83, .23, .035, 49),
                                          (.82, .94, .19, .045, 56), (.29, .96, .20, .033, 30)):
        paint.ellipse(((x - spread) * width, (y - depth) * height,
                       (x + spread) * width, (y + depth) * height), fill=opacity)
    water.alpha_composite(blurred_light(sheen, "#D9E9FB", max(3, height / 34)))

    glints = Image.new("L", size)
    paint = ImageDraw.Draw(glints)
    randomizer = random.Random(2651)
    for _ in range(36):
        depth = randomizer.uniform(.73, .99)
        x = randomizer.uniform(.06, .96)
        radius = randomizer.uniform(.008, .028) * (depth - .39) * width
        y = depth * height
        opacity = round(randomizer.uniform(26, 64) * (1 - .73 * abs(x - .73)))
        paint.ellipse((x * width - radius, y - height * .002, x * width + radius, y + height * .002),
                      fill=opacity)
    water.alpha_composite(blurred_light(glints, "#EDF7FF", max(1, height / 220)))
    return water


def aero_sky():
    size = (960, 540)
    sky = gradient(size, ("#365D96", "#5989C5", "#9DBDEA", "#CCDDF4")).convert("RGBA")
    sky.alpha_composite(sky_light(size))
    sky.alpha_composite(cloud_bands(size))
    for bounds, colors in (
        ((-340, 387, 740, 780), ("#8FB78B", "#A0C389", "#54865D", "#3C6651")),
        ((230, 419, 1250, 775), ("#ADC894", "#9DBB81", "#689063", "#4F7456")),
    ):
        mask = Image.new("L", size)
        ImageDraw.Draw(mask).ellipse(bounds, fill=255)
        sky.paste(gradient(size, colors), mask=mask)
    return sky.convert("RGB")


def aero_glass():
    size = (640, 440)
    scene = gradient(size, ("#EAF4FFD8", "#8DADD44F", "#87AFDB73", "#739CC6B5", "#6A93C2D8"))
    scene.alpha_composite(sky_light(size))
    scene.alpha_composite(cloud_bands(size))
    scene.alpha_composite(lake_reflections(size))
    return scene


def bubble_cover(sky, bubble):
    sky = sky.convert("RGBA")
    for x, y, diameter in ((100, 125, 71), (204, 260, 126), (62, 319, 34), (861, 187, 109),
                           (916, 90, 31), (661, 243, 62), (765, 365, 146), (534, 111, 39),
                           (378, 336, 83), (471, 209, 36), (310, 84, 48)):
        sprite = bubble.resize((diameter, diameter), Image.Resampling.LANCZOS)
        sky.alpha_composite(sprite, (x - diameter // 2, y - diameter // 2))
    return sky.convert("RGB")


def cover(background, trim, rack, grid, beat, ink, clip, frosted=False, material=None):
    canvas = ImageOps.fit(background.convert("RGB"), (512, 216), Image.Resampling.LANCZOS)
    if frosted:
        mask = Image.new("L", canvas.size)
        ImageDraw.Draw(mask).rounded_rectangle((99, 24, 411, 171), 12, fill=255)
        canvas.paste(canvas.filter(ImageFilter.GaussianBlur(8)), mask=mask)
    paint = ImageDraw.Draw(canvas, "RGBA")
    paint.rounded_rectangle((107, 31, 419, 178), 13, fill="#00000045")
    paint.rounded_rectangle((99, 24, 411, 171), 12, fill=rack, outline=trim, width=3)
    paint.rounded_rectangle((110, 33, 400, 62), 5, fill=trim)
    paint.rounded_rectangle((115, 40, 172, 55), 4, fill=grid)
    paint.polygon(((129, 43), (129, 52), (138, 47)), fill=ink)
    paint.rectangle((148, 43, 157, 52), fill=ink)
    for x in (370, 382, 394):
        paint.ellipse((x-3, 46, x+3, 52), fill=ink)
    if material is not None:
        card = material.resize((290, 101), Image.Resampling.LANCZOS)
        canvas.paste(card, (110, 63), card)
        paint = ImageDraw.Draw(canvas, "RGBA")
    paint.rounded_rectangle((111, 69, 399, 159), 5, fill=grid)
    for x in range(136, 400, 26):
        paint.line((x, 70, x, 158), fill=beat, width=1)
    for y in range(82, 158, 15):
        paint.line((112, y, 398, y), fill=beat, width=1)
    for x, y, width in ((146, 97, 52), (199, 113, 34), (235, 89, 63), (254, 127, 95), (332, 97, 39)):
        paint.rounded_rectangle((x, y, x+width, y+9), 2, fill=clip)
        paint.line((x+2, y+1, x+width-2, y+1), fill="#FFFFFF85")
    paint.line((303, 72, 303, 157), fill=ink, width=2)
    return canvas


# Unlisted tokens and surfaces are inherited from the current CWV dark theme.
SKEUO_COLORS = {
    "desktop": "#38231E", "desktopLine": "#C993602B", "panel": "#3E312C", "panelAlt": "#493831",
    "panelLight": "#604838", "panelDark": "#312621", "panelInset": "#211916", "border": "#201511",
    "borderLight": "#947454", "separator": "#261B15", "text": "#E9D9C1", "textDim": "#C1A98D",
    "textBright": "#FFF2DB", "textDisabled": "#AB8F73", "hintText": "#D4BFA4", "accent": "#E4AB59",
    "accentDim": "#A77039", "titleTop": "#635A50", "titleBottom": "#332820",
    "titleActiveTop": "#8A7661", "titleActiveBottom": "#514034", "titleText": "#FFF2DC",
    "toolbarTop": "#534940", "toolbarBottom": "#2E2723", "toolbarLine": "#201611",
    "buttonTop": "#84644B", "buttonBottom": "#503626", "buttonHoverTop": "#9A7453",
    "buttonHoverBottom": "#69462D", "buttonDownTop": "#432A20", "buttonDownBottom": "#6F4D33",
    "buttonBorder": "#2D1C14", "field": "#221C18", "fieldBorder": "#170F0B",
    "fieldFocus": "#E4AB59", "fieldText": "#F2E1C6", "placeholder": "#9B806A",
    "lcd": "#20231A", "lcdText": "#E6C474", "lcdLabel": "#B19A6C", "lcdGhost": "#423923",
    "knobBody": "#6C594A", "knobRim": "#201611", "knobTrack": "#33251D", "knobValue": "#E6B06B",
    "menu": "#3B2B25", "menuHover": "#D89D53", "menuText": "#F0DEC4", "menuShortcut": "#C3AB90",
    "selection": "#E4AB5939", "selectionBorder": "#E4AB59",
    "gridBg": "#31241F", "gridRowWhite": "#42332B", "gridRowBlack": "#372922", "gridBar": "#211711",
    "gridBeat": "#30221A", "gridStep": "#392D26", "gridOctave": "#261A14",
    "rulerTop": "#59443A", "rulerBottom": "#3B2D26", "rulerText": "#E7D2B8",
    "playhead": "#FFD18A", "loopRange": "#E4AB592E", "marker": "#F4BD7F",
    "scrollTrack": "#2A1F19", "scrollThumb": "#85664F", "scrollThumbHover": "#AA8664",
    "note": "#EABC73", "noteTop": "#F3D291", "noteBorder": "#88552C", "noteText": "#372010",
}
AERO_COLORS = {
    "desktop": "#698FC5", "desktopLine": "#35568119",
    "panel": "#C4D8F2", "panelAlt": "#BED3EE", "panelDark": "#A4BFE1D6",
    "panelLight": "#E0ECFA", "panelInset": "#9EBADC", "border": "#6C89B1",
    "borderLight": "#F3F8FF", "shadow": "#192F5770", "separator": "#94B0D4",
    "text": "#1F3657", "textBright": "#142A4A", "textDim": "#435E81", "textDisabled": "#5F7596",
    "textOnAccent": "#F6FAFF", "hintText": "#304969",
    "accent": "#335D99", "accentDim": "#95B9E5", "green": "#3C7749", "greenDim": "#94AE9D",
    "blue": "#376CB5", "yellow": "#846121", "red": "#AF3E50", "redDim": "#E2A7B1",
    "dangerButton": "#E8AEB8", "dangerDisabled": "#E6D3DD",
    "textOnDanger": "#4C2030", "textOnDangerDisabled": "#674457",
    "titleTop": "#D7E7F9", "titleBottom": "#92AFD4", "titleActiveTop": "#E3EEFC",
    "titleActiveBottom": "#81A5D7", "titleText": "#193656",
    "toolbarTop": "#D8E8FA", "toolbarBottom": "#9CBCE6", "toolbarLine": "#799AC5",
    "buttonTop": "#F4F9FF", "buttonBottom": "#9FBCE3", "buttonHoverTop": "#FFFFFF",
    "buttonHoverBottom": "#B2CCED", "buttonDownTop": "#94ADD0", "buttonDownBottom": "#C1D5F0",
    "buttonBorder": "#7493BD", "field": "#E2ECF9", "fieldBorder": "#8FA8CC",
    "fieldFocus": "#3C69A9", "fieldText": "#213D5F", "placeholder": "#5A7296",
    "lcd": "#DCE9FA", "lcdText": "#284677", "lcdLabel": "#456386", "lcdGhost": "#BACBE4",
    "knobBody": "#C4D8F2", "knobRim": "#6A86AD", "knobTrack": "#819CC4",
    "knobValue": "#3C659F", "knobPointer": "#234367",
    "menu": "#E1EBFA", "menuHover": "#365F9A", "menuText": "#1D395A", "menuShortcut": "#4D668A",
    "selection": "#709DD054", "selectionBorder": "#5075AC", "hover": "#335A881F",
    "tooltip": "#ECF3FF", "tooltipText": "#253E60",
    "gridBg": "#86A5D059", "gridRowWhite": "#E9F3FF32", "gridRowBlack": "#597FB82C",
    "gridBar": "#6282AA", "gridBeat": "#91ACD2", "gridStep": "#9CB6DA", "gridOctave": "#758FBA",
    "gridTuning": "#476FA75E", "keyWhite": "#E7EFF9", "keyBlack": "#3E5879", "keyLabel": "#365377",
    "keyWhiteDown": "#739ACD", "keyBlackDown": "#5279AB", "keyEdge": "#97ACC9",
    "rulerTop": "#D5E5FA", "rulerBottom": "#A0BCE1", "rulerText": "#294669",
    "playhead": "#2D5292", "loopRange": "#527AB849", "marker": "#345C9A",
    "scrollTrack": "#A4BDDC", "scrollThumb": "#6F8FBA", "scrollThumbHover": "#5677A6",
    "note": "#8DC599", "noteTop": "#B1D9B7", "noteBorder": "#467755", "noteText": "#193C2B",
    "noteSelected": "#E99BA3", "noteSelectedTop": "#F3BEC5", "noteSelectedBorder": "#A05F73",
    "noteGhost": "#4B648E6F",
    "meterLow": "#3E805C", "meterMid": "#9B772C", "meterHigh": "#AF4B60", "meterBack": "#A7BEDB",
}


def surface(filename, opacity, fit="stretch"):
    return {"file": f"assets/{filename}.png", "opacity": opacity, "fit": fit}


def skeuomorphism(source):
    wood = photograph(source / "wood.webp", (768, 512), "#26140F", "#856340")
    leather = photograph(source / "leather.webp", (384, 384), "#241810", "#6C4F3B")
    brushed = photograph(source / "brushed.webp", (384, 80), "#3C3027", "#A09687")
    brass = gradient((96, 32), ("#F8DAAA80", "#D4AB6A40", "#3E2D1C36", "#B1804754"))
    preview = cover(wood, "#A67D4E", "#392921", "#251D18", "#56443A", "#F2C783", "#CBA177")
    return {
        "name": {"en": "Skeuomorphism", "zh": "\u62df\u7269\u98ce", "ja": "\u30b9\u30ad\u30e5\u30fc\u30e2\u30fc\u30d5\u30a3\u30ba\u30e0"},
        "colors": SKEUO_COLORS,
        "textures": {
            "desktop": surface("wood", .95, "cover"), "panel": surface("leather", .62, "cover"),
            "titleBar": surface("brushed", .40), "toolbar": surface("brushed", .42),
            "button": surface("brass", .58),
        },
        "homepage": SKEUO_REFERENCE,
    }, {"wood": wood, "leather": leather, "brushed": brushed, "brass": brass, "cover": preview}, SKEUO_CREDITS


def frutiger_aero():
    bubble = soap_bubble()
    sky = aero_sky()
    glass = aero_glass()
    water = lake_reflections((512, 288))
    jelly = gradient((96, 32), ("#FAFCFFDE", "#E7F0FBB0", "#C6D9F541", "#7896C46E", "#D7E6FC6B"))
    preview = cover(bubble_cover(sky, bubble), "#E3EEFC", "#C4D8F284", "#C1D5F044", "#7E9EC76D",
                    "#345D97", "#82B795", frosted=True, material=glass)
    return {
        "name": {"en": "Frutiger Aero", "zh": "FA \u98ce", "ja": "\u30d5\u30eb\u30c6\u30a3\u30ac\u30fc\u30fb\u30a8\u30a2\u30ed"},
        "colors": AERO_COLORS,
        "windowGlass": {"blur": 16, "tintOpacity": .65, "riseSpeed": 23},
        "textures": {
            "desktop": surface("sky", 1.0, "cover"), "panel": surface("glass", .78),
            "arrangement": surface("water", .24), "pianoRoll": surface("water", .20),
            "glassDecoration": surface("bubble", .75),
            "titleBar": surface("jelly", .38), "toolbar": surface("jelly", .38),
            "button": surface("jelly", .68),
        },
        "homepage": AERO_REFERENCE,
    }, {"sky": sky, "glass": glass, "water": water, "jelly": jelly,
        "bubble": bubble, "cover": preview}, AERO_CREDITS


def write_archive(target, pack_id, definition):
    appearance, images, credits = definition
    manifest = {
        "formatVersion": 1, "id": pack_id, "base": "dark",
        "author": "Centweave", "license": "CC0-1.0", "cover": "assets/cover.png", **appearance,
    }
    palette = (ROOT / "src/ui/ThemePack.cpp").read_text(encoding="utf-8")
    for key in appearance["colors"]:
        if f"COLOR({key})" not in palette:
            raise ValueError(f"Unknown theme palette key: {key}")

    legal_text = (ROOT / "resources/soundfonts/CC0-1.0.txt").read_bytes()
    notice = f"Centweave theme assets | CC0-1.0\n{CC0}\n\n{credits}\n".encode() + legal_text
    with ZipFile(target, "w") as archive:
        def write(name, data):
            archive.writestr(ZipInfo(name), data, compress_type=ZIP_DEFLATED, compresslevel=9)

        write("manifest.json", (json.dumps(manifest, ensure_ascii=False, indent=2) + "\n").encode())
        write("LICENSE.txt", notice)
        for name, image in images.items():
            buffer = BytesIO()
            image.save(buffer, format="PNG", optimize=True)
            write(f"assets/{name}.png", buffer.getvalue())
    print(f"{target.name}: {target.stat().st_size} bytes, sha256 {sha256(target.read_bytes()).hexdigest()}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("skeuo_assets", type=Path, nargs="?",
                        help="CC0 Memos Plus skeuomorphism assets directory (omit to build FA only)")
    args = parser.parse_args()
    directory = ROOT / "resources/theme-packs"
    directory.mkdir(exist_ok=True)
    if args.skeuo_assets is not None:
        write_archive(directory / "skeuomorphism.cwt", "skeuomorphism", skeuomorphism(args.skeuo_assets))
    write_archive(directory / "frutiger-aero.cwt", "frutiger-aero", frutiger_aero())


if __name__ == "__main__":
    main()
