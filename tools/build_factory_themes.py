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
AERO_REFERENCE = "https://cari.institute/aesthetics/frutiger-aero"
SKEUO_CREDITS = (
    "Dark Wood | https://polyhaven.com/a/dark_wood | Dimitrios Savva (photography), "
    "Rico Cilliers (tiling), Dario Barresi (baking) | CC0-1.0\n"
    "Leather White | https://polyhaven.com/a/leather_white | Rob Tuytel | CC0-1.0\n"
    "Brushed aluminium and prepared WebP inputs | Memos Plus skeuomorphism pack | CC0-1.0\n"
    "Centweave converted, resized and toned the input images for the DAW surfaces.\n"
    "Centweave covers and brass highlights | original procedural artwork | CC0-1.0\n"
)
AERO_CREDITS = (
    "Meadow: Hochsal Field | Adrian Kubasa | https://polyhaven.com/a/hochsal_field | CC0-1.0\n"
    "Towers: Skyline Frankfurt am Main 2019 | Marco Almbauer | CC0-1.0\n"
    "https://commons.wikimedia.org/wiki/File:Skyline_Frankfurt_am_Main_2019.jpg\n"
    "Centweave cropped, masked, recolored and composited the photographs.\n"
    "Sky, clouds, bubbles, glass highlights and cover graphics | original Centweave artwork | CC0-1.0\n"
    f"Style reference: {AERO_REFERENCE}\n"
    "Context: https://uwaterloo.ca/computer-museum/exhibits/frutiger-aero-future-2000s\n"
    "Bubble motion reference: https://linusheidfeld.com/project/frutiger-aero\n"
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
            rim = math.exp(-((distance - .975) / .021)**2)
            film = math.exp(-((distance - .906) / .041)**2)
            upper_light = max(0, math.cos(angle + 2.22))**3
            lower_light = max(0, math.cos(angle - 1.02))**5
            reflection = math.exp(-(((u + .28) / .31)**2 + ((v + .62 + u * .46) / .09)**2))
            glint = math.exp(-(((u - .50) / .14)**2 + ((v - .51 + u * .6) / .083)**2))
            hue = (.61 + angle / (2 * math.pi) + .11 * math.sin(3 * angle + 10 * distance)) % 1
            shine = min(1, .25 + .74 * reflection + .58 * glint + .75 * rim * upper_light)
            rgb = colorsys.hsv_to_rgb(hue, .68 * (1 - shine), 1)
            edge = min(1, (1 - distance) * radius)
            opacity = edge * min(.97, .008 + rim * (.25 + .64 * upper_light) +
                                 film * (.14 + .50 * lower_light) + .80 * reflection + .43 * glint)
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
    rng = random.Random(182)
    for x, y, length, depth, strength in ((.17, .29, .36, .15, 248), (.39, .49, .38, .071, 199),
                                         (.83, .31, .34, .15, 240), (.11, .54, .23, .055, 178),
                                         (.63, .60, .29, .054, 177)):
        cloud = Image.new("L", size)
        paint = ImageDraw.Draw(cloud)
        for i in range(25):
            offset = rng.uniform(-.44, .44)
            top = rng.uniform(-.35, .30) + .76 * abs(offset)
            span = rng.uniform(.08, .38)
            tall = rng.uniform(.26, .72) * (1 - abs(offset))
            cx = (x + offset * length) * width
            cy = (y + top * depth) * height
            half_width = span * length * width / 2
            half_height = tall * depth * height / 2
            paint.ellipse((cx - half_width, cy - half_height, cx + half_width, cy + half_height),
                          fill=strength if i % 4 else strength * 8 // 9)
        shade = Image.new("L", size)
        shade.paste(cloud, (0, round(depth * height * .16)))
        clouds.alpha_composite(blurred_light(shade, "#B7DEF5", max(1, height * .008)))
        clouds.alpha_composite(blurred_light(cloud, "#FFFEF6", max(1, height * depth * .09)))
    return clouds


AERO_ART = ROOT / "tools/theme-art"


def city_skyline(size, ridge):
    """Isolate the glass façades in the CC0 photo, leaving the sky and streets out."""
    width, height = size
    skyline = Image.new("RGBA", size)
    with Image.open(AERO_ART / "glass-towers.webp") as image:
        photo = image.convert("L")
    # Roof outlines in the source crop. The lower edge is always behind the turf,
    # even where the hill descends. Haze increases towards the foot of each tower.
    def towers(x, span, roof, floor, haze):
        left, right = roof[0][0], roof[-1][0]
        top = min(y for _, y in roof)
        mask = Image.new("L", photo.size)
        ImageDraw.Draw(mask).polygon([*roof, (right, floor), (left, floor)], fill=255)
        crop = (left, top, right, floor)
        light = photo.crop(crop)
        facade = ImageOps.colorize(light, "#287DAA", "#FDFFFF", "#91D6ED",
                                   blackpoint=17, whitepoint=207, midpoint=93).convert("RGBA")
        mist = gradient(light.size, ("#E6FAFF00", "#CBF3FF15", "#D4F5FFA8"))
        facade.alpha_composite(mist)
        facade.putalpha(mask.crop(crop).point(lambda p: p * (1 - haze)))
        # Enlarge the whole skyline about the central tower. Scaling the
        # positions as well as the façades keeps neighbouring roofs aligned.
        scale, pivot = 1.19, .74
        pos, w = round((pivot + (x - pivot) * scale) * width), round(span * scale * width)
        h = round(w * light.height / light.width)
        ground = max(ridge[pos:pos + w]) + round(height * .012)
        skyline.alpha_composite(facade.resize((w, h), Image.Resampling.LANCZOS), (pos, ground - h))

    towers(.497, .061, [(879, 146), (895, 144), (930, 146), (930, 194),
                        (940, 194), (940, 145), (966, 138), (993, 141)], 256, .41)
    towers(.629, .059, [(289, 139), (302, 136), (349, 136), (350, 105),
                        (360, 100), (360, 61), (395, 54), (405, 55), (454, 100)], 256, .32)
    towers(.845, .056, [(168, 118), (192, 117), (192, 134), (222, 132), (242, 136)], 239, .34)
    towers(.892, .046, [(351, 106), (360, 101), (360, 62), (395, 55), (405, 56), (454, 100)], 185, .24)
    towers(.542, .099, [(6, 93), (34, 91), (34, 84), (82, 85), (135, 90),
                        (135, 97), (160, 103), (160, 153), (200, 156)], 292, .17)
    towers(.718, .082, [(748, 22), (758, 19), (778, 17), (799, 19), (799, 59),
                        (813, 55), (862, 60)], 240, .10)
    towers(.676, .057, [(703, 198), (715, 191), (756, 191), (756, 214), (785, 214)], 325, .08)
    towers(.796, .056, [(898, 199), (915, 198), (915, 191), (948, 191), (948, 198),
                        (958, 198)], 323, .07)
    return skyline


def meadow(size, ridge):
    """Fit the sunlit field to a rolling crest, keeping the near grass in focus."""
    width, height = size
    top = min(ridge)
    with Image.open(AERO_ART / "meadow.webp") as image:
        grass = image.convert("L")
    grass = ImageOps.autocontrast(grass, cutoff=(1, 1))
    turf = ImageOps.colorize(grass, "#186020", "#FBFFAD", "#74BC30", midpoint=128)
    # Preserve the photographed light from the upper right. Follow the contour
    # with narrow strips rather than stretching a flat horizon across the city.
    mesh = []
    for x in range(0, width, 8):
        end = min(width, x + 8)
        y0, y1 = ridge[x] - top, ridge[end - 1] - top
        u, v = x * grass.width / width, end * grass.width / width
        # Leave a few extra source rows under the feathered crest.
        a = 6 - y0 * (grass.height - 6) / (height - top - y0)
        b = 6 - y1 * (grass.height - 6) / (height - top - y1)
        mesh.append(((x, 0, end, height - top), (u, a, u, grass.height, v, grass.height, v, b)))
    field = turf.transform((width, height - top), Image.Transform.MESH, mesh, Image.Resampling.BICUBIC)
    depth = gradient(field.size, ("#FFFFFF", "#000000", "#000000")).convert("L")
    field = Image.composite(field.filter(ImageFilter.GaussianBlur(1.4)), field, depth).convert("RGBA")
    field.alpha_composite(gradient(field.size, ("#EEFF957A", "#BAEE4709", "#1B660F39")))
    mask = Image.new("L", field.size)
    ImageDraw.Draw(mask).polygon([(x, y - top) for x, y in enumerate(ridge)] +
                                 [(width, field.height), (0, field.height)], fill=255)
    field.putalpha(mask.filter(ImageFilter.GaussianBlur(.65)))
    return field


def aero_sky():
    size = width, height = (1920, 1080)
    sky = gradient(size, ("#1F70CB", "#4DA8ED", "#9BDDFA", "#EEF8DC")).convert("RGBA")
    sky.alpha_composite(sky_light(size))
    sky.alpha_composite(cloud_bands(size))
    ridge = [round(height * (.821 + .024 * math.sin(6.65 * x / width + .27)
                             - .014 * math.sin(12.3 * x / width - .6))) for x in range(width)]
    sky.alpha_composite(city_skyline(size, ridge))
    sky.alpha_composite(meadow(size, ridge), (0, min(ridge)))
    return sky.convert("RGB")


def aero_glass(sky):
    size = (640, 360)
    scene = sky.resize(size, Image.Resampling.LANCZOS).filter(ImageFilter.GaussianBlur(8)).convert("RGBA")
    # Let the live backdrop show through the middle. Retain hints of the wallpaper
    # near the edges even where editor windows cover the entire workspace.
    shade = gradient(size, ("#000000", "#000000", "#202020", "#999999")).convert("L")
    scene.putalpha(shade)
    sheen = Image.new("L", size)
    ImageDraw.Draw(sheen).ellipse((-80, -135, 490, 128), fill=117)
    scene.alpha_composite(blurred_light(sheen, "#F6FFFF", 40))
    return scene


def glass_highlight(size):
    width, height = size
    glint = gradient(size, ("#F8FFFFA8", "#E8FDFF31", "#EAFBFF00", "#D7F9FF00", "#D7F9FF23"))
    reflection = Image.new("L", size)
    ImageDraw.Draw(reflection).ellipse((-width * .16, -height * .8, width * .96, height * .45), fill=96)
    glint.alpha_composite(blurred_light(reflection, "#FFFFFF", height * .15))
    return glint


def bubble_cover(sky, bubble):
    sky = sky.convert("RGBA")
    scale = sky.width / 960
    for x, y, diameter in ((100, 125, 71), (204, 260, 126), (62, 319, 34), (861, 187, 109),
                           (916, 90, 31), (661, 243, 62), (765, 365, 146), (534, 111, 39),
                           (378, 336, 83), (471, 209, 36), (310, 84, 48)):
        size = round(diameter * scale)
        sprite = bubble.resize((size, size), Image.Resampling.LANCZOS)
        sky.alpha_composite(sprite, (round(x * scale) - size // 2, round(y * scale) - size // 2))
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
    "desktop": "#479CD9", "desktopLine": "#FFFFFF09",
    "panel": "#E6F7FC", "panelAlt": "#DDF2F8D2", "panelDark": "#BBE1F0A8",
    "panelLight": "#F2FCFFEB", "panelInset": "#BDDFEBD8", "border": "#4D8BA8",
    "borderLight": "#F6FFFF", "shadow": "#10415C47", "separator": "#43849F66",
    "text": "#1F3657", "textBright": "#142A4A", "textDim": "#435E81", "textDisabled": "#5F7596",
    "textOnAccent": "#F6FAFF", "hintText": "#304969",
    "accent": "#17678D", "accentDim": "#86C9E4", "green": "#3C7749", "greenDim": "#9FBF95",
    "blue": "#376CB5", "yellow": "#846121", "red": "#AF3E50", "redDim": "#E2A7B1",
    "dangerButton": "#E8AEB8", "dangerDisabled": "#E6D3DD",
    "textOnDanger": "#4C2030", "textOnDangerDisabled": "#674457",
    "titleTop": "#E4F7FE", "titleBottom": "#A6DEF2", "titleActiveTop": "#F0FDFF",
    "titleActiveBottom": "#93D6F0", "titleText": "#123D55",
    "toolbarTop": "#E9F8FDD6", "toolbarBottom": "#B6E3F3CB", "toolbarLine": "#549CB7",
    "buttonTop": "#EFFCFFDA", "buttonBottom": "#A8DFF2C4", "buttonHoverTop": "#FFFFFF",
    "buttonHoverBottom": "#B6EEFB", "buttonDownTop": "#80C7E1", "buttonDownBottom": "#BCEAF3",
    "buttonBorder": "#5899B368", "field": "#EBF9FCEB", "fieldBorder": "#6FA6BD",
    "fieldFocus": "#3C69A9", "fieldText": "#213D5F", "placeholder": "#5A7296",
    "lcd": "#DCE9FA", "lcdText": "#284677", "lcdLabel": "#456386", "lcdGhost": "#BACBE4",
    "knobBody": "#C4D8F2", "knobRim": "#6A86AD", "knobTrack": "#819CC4",
    "knobValue": "#3C659F", "knobPointer": "#234367",
    "menu": "#E1EBFA", "menuHover": "#365F9A", "menuText": "#1D395A", "menuShortcut": "#4D668A",
    "selection": "#709DD054", "selectionBorder": "#5075AC", "hover": "#335A881F",
    "tooltip": "#ECF3FF", "tooltipText": "#253E60",
    "gridBg": "#B8E3F33C", "gridRowWhite": "#EFFDFF30", "gridRowBlack": "#3C89AC22",
    "gridBar": "#296481A0", "gridBeat": "#4A85A376", "gridStep": "#5895AD53", "gridOctave": "#38799489",
    "gridTuning": "#476FA75E", "keyWhite": "#E7EFF9", "keyBlack": "#3E5879", "keyLabel": "#365377",
    "keyWhiteDown": "#739ACD", "keyBlackDown": "#5279AB", "keyEdge": "#97ACC9",
    "rulerTop": "#E7F8FEBE", "rulerBottom": "#B5DEEDBF", "rulerText": "#1B465C",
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
            "button": surface("brass", .58), "scorePreview": surface("leather", .24, "cover"),
        },
        "homepage": SKEUO_REFERENCE,
    }, {"wood": wood, "leather": leather, "brushed": brushed, "brass": brass, "cover": preview}, SKEUO_CREDITS


def frutiger_aero():
    bubble = soap_bubble(192)
    sky = aero_sky()
    glass = aero_glass(sky)
    strip = glass_highlight((384, 64))
    button = glass_highlight((96, 36))
    preview = cover(bubble_cover(sky, bubble), "#F0FDFFA6", "#CDEFFD71", "#D3F5FD3D", "#4788A57C",
                    "#206187", "#9FE56D", frosted=True)
    return {
        "name": {"en": "Frutiger Aero", "zh": "FA \u98ce", "ja": "\u30d5\u30eb\u30c6\u30a3\u30ac\u30fc\u30fb\u30a8\u30a2\u30ed"},
        "colors": AERO_COLORS,
        "windowGlass": {"blur": 11, "tintOpacity": .48, "riseSpeed": 22},
        "textures": {
            "desktop": surface("sky", 1.0, "cover"), "panel": surface("glass", .66),
            "glassDecoration": surface("bubble", .90),
            "titleBar": surface("strip", .67), "toolbar": surface("strip", .44),
            "button": surface("button", .72), "scorePreview": surface("glass", .44),
        },
        "homepage": AERO_REFERENCE,
    }, {"sky": sky, "glass": glass, "strip": strip, "button": button,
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
