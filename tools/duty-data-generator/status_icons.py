#!/usr/bin/env python3
"""The offline half of generate.py --status-icons.

The Desktop shows a status-effect icon in front of a status name when it displays a mechanic
reminder (眩晕, Stun, スタン ...). This module never touches the network: generate.py fetches
the XIVAPI ``Status`` sheet (en / ja names and icon ids), the CN and TC clients' ``Status.csv``
at one resolved commit each, and the chosen icons; this module picks the curated statuses,
merges their names in four client languages and writes

  - src/Desktop/resources/icons/statuses/icon_<icon_id>.png
  - src/Desktop/resources/icons/statuses.json

only after every download succeeded. Row ids are shared by all clients. A status the TC
client lacks takes the OpenCC conversion of its zh-Hans name (game_names.Converter), recorded
per row as ``zh_hant_source``. The data is display-only: nothing here is stored in reminder text.
"""

from __future__ import annotations

import csv
import hashlib
import io
import json
import os
import re
import struct
import sys
import zlib

import game_names
import output_files

ICON_ROOT = os.path.join(game_names.REPO, "src", "Desktop", "resources", "icons")
ICON_DIR_NAME = "statuses"
MANIFEST_NAME = "statuses.json"
SHEET = "Status"
XIVAPI_FIELDS = "Name,Icon"
XIVAPI_LANGUAGES = ("en", "ja")
# The Status sheet runs to some 5,000 rows; 40 pages of 500 leave room for later patches.
XIVAPI_MAX_PAGES = 40
MIN_MATCH_LENGTH = 2
GENERATOR = "tools/duty-data-generator/generate.py --status-icons"
# Bound both the encoded file and pixel data. The bundled status icons are 48 × 64 pixels.
MAX_ICON_PNG_BYTES = 16 * 1024 * 1024
MAX_ICON_SIDE = 1024

# key, canonical Status row, extra rows. The canonical row is the generic, most widely used row
# of that name whose icon carries no stack badge. status_ids then lists every row with the same
# zh-Hans, English and Japanese names and the same icon. Extra rows use the same icon for the same
# effect but spell one name differently; their spellings follow the canonical one in `names`.
CURATED = (
    # Control and movement
    ("stun", 2, ()),
    ("heavy", 14, ()),
    ("bind", 13, ()),
    ("sleep", 3, ()),
    ("silence", 7, ()),
    ("paralysis", 17, ()),
    ("slow", 9, ()),
    ("blind", 15, ()),
    ("petrification", 1, ()),
    ("stone_curse", 437, ()),
    ("deep_freeze", 1150, ()),
    ("pacification", 6, ()),
    ("amnesia", 5, ()),
    ("seduced", 227, ()),
    ("doom", 210, ()),
    ("throttle", 700, ()),
    ("toad", 439, ()),
    ("imp", 613, ()),
    ("fetters", 504, ()),
    ("prey", 420, ()),
    ("acceleration_bomb", 1072, ()),
    ("pyretic", 639, ()),
    ("out_of_the_action", 626, ()),
    # Damage over time
    ("poison", 18, ()),
    ("toxicosis", 2735, ()),
    ("bleeding", 273, ()),
    ("flesh_wound", 264, ()),
    ("stab_wound", 265, ()),
    ("concussion", 266, (1519,)),  # en "Drubbed"
    ("burns", 250, ()),
    ("frostbite", 268, ()),
    ("windburn", 235, ()),
    ("sludge", 270, ()),
    ("electrocution", 271, ()),
    ("dropsy", 272, ()),
    ("disease", 181, ()),
    # Damage dealt / taken, healing, HP
    ("vulnerability_up", 64, ()),
    ("physical_vulnerability_up", 56, ()),
    ("magic_vulnerability_up", 60, (3536,)),  # ja 被魔法ダメージ上昇
    ("vulnerability_down", 63, ()),
    ("damage_up", 61, ()),
    ("damage_down", 62, ()),
    ("hp_recovery_down", 2852, ()),
    ("healing_magic_down", 422, ()),
    ("hp_penalty", 22, (1089,)),  # zh-Hans 最大体力减少, zh-Hant 最大HP減少
    ("weakness", 43, ()),
    ("brink_of_death", 44, ()),
    # Elemental resistance (the non-stacking "II" rows raid mechanics apply)
    ("fire_resistance_down_ii", 1137, ()),
    ("ice_resistance_down_ii", 2465, ()),
    ("wind_resistance_down_ii", 1052, ()),
    ("earth_resistance_down_ii", 1053, ()),
    ("lightning_resistance_down_ii", 1026, ()),
    ("water_resistance_down_ii", 1025, ()),
)

# Common statuses deliberately left out: their zh-Hans name is an everyday word that would
# match ordinary sentences in a reminder, or no generic row exists. Kept here for the record.
EXCLUDED = {
    "haste": "加速: everyday word (加速旋转) and a substring of 加速度炸弹",
    "invincibility": "无敌: everyday word, also used for tank invulnerabilities",
    "down_for_the_count": "击倒: everyday verb (击倒小怪)",
    "confused": "混乱: everyday word",
    "terror": "恐怖: everyday word",
    "hysteria": "恐慌: everyday word",
    "infirmity": "虚弱: everyday word",
    "leaden": "沉重: everyday word",
    "minimum": "缩小: everyday verb (圈缩小)",
    "zombification": "僵尸: also names zombie enemies",
    "sustained_damage": "持续伤害: generic phrase for any damage over time",
    "levitation": "浮空: everyday word",
    "transfiguration": "变身: everyday word",
    "frozen": "凝冻: only a stacking icon exists",
    "curse": "no generic Curse row; 诅咒 is the one-off Accursed Pox",
}

# Names of a curated status that are also everyday words: matched, they would put a status icon in
# front of ordinary text (伤害加重, 治疗压力加重; "Heavy tankbuster on MT"; "Slow down"). They go to
# left_out_names like the one-character names, and the status keeps its other names (owner,
# 2026-12-06; audit 2026-12-06, R2a-5).
EXCLUDED_NAMES = {
    "heavy": {"zh-Hans": ("加重",), "zh-Hant": ("加重",), "en": ("Heavy",)},
    "slow": {"en": ("Slow",)},
}

LANGUAGES = ("zh-Hans", "zh-Hant", "en", "ja")

NOTE = ("状态效果图标与四种客户端语言的状态名，仅供显示，不写入提醒正文。"
        "icon_id 取自规范行（同名状态中最常用、图标不带叠层数字的一行）；"
        "status_ids 列出简中、英、日名称与图标都和规范行相同的全部行，以及同一图标、同一效果但写法不同的行。"
        "names 中每种语言的第一个名称为该客户端的游戏内原文，其后为游戏对同一效果的其他写法。"
        "少于 2 个字符的名称，以及同时是日常用词的名称（加重、Heavy、Slow），不参与匹配，记入 left_out_names。"
        "部分名称互为子串（如 受伤加重 / 物理受伤加重、ダメージ上昇 / 被ダメージ上昇、石化 / 石化的诅咒），"
        "匹配时应先长后短；英文名应区分大小写并按整词匹配。"
        "zh_hant_source 为 client 表示繁中客户端原文，opencc 表示由简中名转换。"
        "图标与名称 © SQUARE ENIX CO., LTD.，见 LICENSE-NOTE.md。")


# --------------------------------------------------------------------------- sources


def check_curation(curated=None, excluded=None):
    """Every curated key is unique and none is also listed as left out."""
    keys = [entry[0] for entry in (CURATED if curated is None else curated)]
    if len(set(keys)) != len(keys) or set(keys) & set(EXCLUDED if excluded is None else excluded):
        raise game_names.SourceError("CURATED keys must be unique and must not appear in EXCLUDED")


def xivapi_rows(fields_by_row):
    """{row_id: {"name", "icon", "path_hr1"}} from fetch_name_sheet's {row_id: fields}."""
    rows = {}
    for row_id, fields in fields_by_row.items():
        icon = fields.get("Icon") or {}
        rows[int(row_id)] = {"name": (fields.get("Name") or "").strip(),
                             "icon": int(icon.get("id") or 0),
                             "path_hr1": icon.get("path_hr1") or ""}
    return rows


def parse_status_csv(text):
    """{row_id: {"name", "icon"}} from a SaintCoinach Status.csv (column names on its 2nd row)."""
    table = list(csv.reader(io.StringIO(text)))
    if len(table) < 3:
        raise game_names.SourceError("Status.csv has no column header row")
    header = table[1]
    try:
        name_at, icon_at = header.index("Name"), header.index("Icon")
    except ValueError as error:
        raise game_names.SourceError("Status.csv lacks the Name or Icon column") from error
    rows = {}
    for record in table[3:]:
        if record and record[0].strip().isdigit():
            if max(name_at, icon_at) >= len(record):
                # A short row means the file is cut off or not this sheet: fail with the one-line
                # SourceError, not an IndexError traceback (audit 2026-12-06, N3-4).
                raise game_names.SourceError("Status.csv row %s is shorter than its header" % record[0].strip())
            rows[int(record[0])] = {"name": record[name_at].strip(),
                                    "icon": int(record[icon_at] or 0)}
    return rows


def client_version(message):
    """The client build a datamining commit message names, such as 2026.11.25.0000.0000."""
    match = re.search(r"\b(\d{4}\.\d{2}\.\d{2}\.\d{4}\.\d{4})\b", message or "")
    return match.group(1) if match else None


def datamining_provenance(fetched):
    """Where one Status.csv came from: repository, commit, client build and file digest.

    Not the request URLs: the manifest lives under src/, where the static boundary check
    allows no GitHub API or raw-content host name (NET-007).
    """
    digests = [entry["sha256"] for entry in fetched["requests"]
               if entry["url"].endswith("/" + SHEET + ".csv")]
    if len(digests) != 1:
        raise game_names.SourceError("%s: expected one %s.csv download, found %d"
                                     % (fetched["repository"], SHEET, len(digests)))
    return {"repository": fetched["repository"], "ref": fetched["ref"],
            "commit": fetched["commit"],
            "client_version": client_version(fetched.get("commit_message")),
            "file": SHEET + ".csv", "sha256": digests[0]}


# --------------------------------------------------------------------------- merging


def merged_row(row_id, sheets, cn, tc):
    en, ja = sheets["en"].get(row_id), sheets["ja"].get(row_id)
    if en is None or ja is None or row_id not in cn:
        return None
    zh_hant = tc.get(row_id)
    return {"id": row_id, "icon": en["icon"], "path_hr1": en["path_hr1"],
            "cn_icon": cn[row_id]["icon"], "zh-Hans": cn[row_id]["name"],
            "zh-Hant": zh_hant["name"] if zh_hant else "",
            "tc_icon": zh_hant["icon"] if zh_hant else None,
            "en": en["name"], "ja": ja["name"]}


def merge_rows(sheets, cn, tc):
    """{row_id: merged row} for every Status row both XIVAPI languages and the CN client have."""
    rows = {}
    for row_id in sheets["en"]:
        row = merged_row(row_id, sheets, cn, tc)
        if row is not None:
            rows[row_id] = row
    return rows


def same_status(a, b):
    return all(a[field] == b[field] for field in ("icon", "zh-Hans", "en", "ja"))


def add_name(names, left_out, name, excluded=()):
    """Adds ``name`` to ``names``, or to ``left_out`` when it is too short to match or one of the
    ``excluded`` everyday words."""
    if not name or name in names or name in left_out:
        return
    (left_out if len(name) < MIN_MATCH_LENGTH or name in excluded else names).append(name)


def build_row(key, canonical_id, alias_ids, rows, convert):
    """One manifest row (without its PNG facts) for a curated status."""
    canonical = rows.get(canonical_id)
    if canonical is None:
        raise game_names.SourceError("%s: Status row %d is missing from a source"
                                     % (key, canonical_id))
    if not all(canonical[lang] for lang in ("zh-Hans", "en", "ja")):
        raise game_names.SourceError("%s: Status row %d has an empty name" % (key, canonical_id))
    if canonical["cn_icon"] != canonical["icon"]:
        raise game_names.SourceError("%s: CN icon %d differs from XIVAPI icon %d"
                                     % (key, canonical["cn_icon"], canonical["icon"]))
    status_ids = [row["id"] for row in rows.values() if same_status(row, canonical)]
    for alias_id in alias_ids:
        alias = rows.get(alias_id)
        if alias is None or alias["icon"] != canonical["icon"]:
            raise game_names.SourceError("%s: extra row %d is missing or uses another icon"
                                         % (key, alias_id))
        status_ids += [row["id"] for row in rows.values()
                       if same_status(row, alias) and row["id"] not in status_ids]
    ordered = [canonical] + [rows[i] for i in status_ids if i != canonical_id]

    names = {lang: [] for lang in LANGUAGES}
    left_out = {lang: [] for lang in LANGUAGES}
    excluded = EXCLUDED_NAMES.get(key, {})
    zh_hant_source = "client"
    if canonical["zh-Hant"] and canonical["tc_icon"] == canonical["icon"]:
        tc_rows = ordered
    else:
        zh_hant_source = "opencc"
        tc_rows = []
        add_name(names["zh-Hant"], left_out["zh-Hant"], convert(canonical["zh-Hans"]), excluded.get("zh-Hant", ()))
    for row in ordered:
        for lang in ("zh-Hans", "en", "ja"):
            add_name(names[lang], left_out[lang], row[lang], excluded.get(lang, ()))
    for row in tc_rows:
        if row["tc_icon"] == canonical["icon"]:
            add_name(names["zh-Hant"], left_out["zh-Hant"], row["zh-Hant"], excluded.get("zh-Hant", ()))

    path = canonical["path_hr1"]
    if not path.endswith("_hr1.tex"):
        icon = canonical["icon"]
        path = "ui/icon/%06d/%06d_hr1.tex" % (icon // 1000 * 1000, icon)
    result = {"key": key, "status_ids": sorted(status_ids), "icon_id": canonical["icon"],
              "file": "%s/icon_%d.png" % (ICON_DIR_NAME, canonical["icon"]),
              "source_path": path, "names": names, "zh_hant_source": zh_hant_source}
    left_out = {lang: values for lang, values in left_out.items() if values}
    if left_out:
        result["left_out_names"] = left_out
    return result


def build_rows(rows, convert, curated=None):
    """The manifest rows of every curated status (CURATED unless another table is given)."""
    return [build_row(key, canonical, aliases, rows, convert)
            for key, canonical, aliases in (CURATED if curated is None else curated)]


def _png_chunks(body):
    if body[:8] != b"\x89PNG\r\n\x1a\n":
        raise game_names.SourceError("the asset endpoint did not return a PNG")
    offset = 8
    while len(body) - offset >= 12:
        length, kind = struct.unpack_from(">I4s", body, offset)
        checksum = offset + 8 + length
        end = checksum + 4
        if end > len(body):
            raise game_names.SourceError("truncated PNG chunk")
        if not re.fullmatch(rb"[A-Za-z]{2}[A-Z][A-Za-z]", kind):
            raise game_names.SourceError("invalid PNG chunk type")
        if zlib.crc32(body[offset + 4:checksum]) != struct.unpack_from(">I", body, checksum)[0]:
            raise game_names.SourceError("PNG chunk CRC mismatch: %s" % kind.decode("ascii"))
        if kind == b"IEND" and (length or end != len(body)):
            raise game_names.SourceError("invalid PNG IEND")
        yield kind, body[offset + 8:checksum]
        offset = end


def _png_scanline_groups(width, height, bits_per_pixel, interlace):
    # Each Adam7 pass has its own rectangle of sampled pixels and its own scanline width.
    passes = ((0, 0, 1, 1),) if not interlace else (
        (0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4),
        (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2),
    )
    for x, y, dx, dy in passes:
        columns = (width - x + dx - 1) // dx
        rows = (height - y + dy - 1) // dy
        if columns and rows:
            yield 1 + (columns * bits_per_pixel + 7) // 8, rows


def _check_png_pixels(compressed, groups):
    groups = tuple(groups)
    expected = sum(stride * rows for stride, rows in groups)
    decoder = zlib.decompressobj()
    try:
        pixels = decoder.decompress(compressed, expected + 1)
    except zlib.error as error:
        raise game_names.SourceError("invalid PNG image data") from error
    if not decoder.eof or len(pixels) != expected:
        raise game_names.SourceError("PNG image data does not match its dimensions")
    # A display decoder may ignore padding in the last IDAT. Bundled files must contain
    # exactly one compressed image stream, with no extra bytes to publish or hash.
    if decoder.unused_data:
        raise game_names.SourceError("PNG contains bytes after the compressed image stream")
    start = 0
    for stride, rows in groups:
        end = start + stride * rows
        if any(value > 4 for value in pixels[start:end:stride]):
            raise game_names.SourceError("invalid PNG scanline filter")
        start = end


def png_size(body):
    """Return the dimensions once the PNG container and filtered image data are complete."""
    if len(body) > MAX_ICON_PNG_BYTES:
        raise game_names.SourceError("PNG exceeds %d bytes" % MAX_ICON_PNG_BYTES)
    chunks = _png_chunks(body)
    kind, header = next(chunks, (None, b""))
    if kind != b"IHDR" or len(header) != 13:
        raise game_names.SourceError("missing or truncated PNG IHDR")
    width, height, depth, color_type, compression, filter_method, interlace = struct.unpack(
        ">IIBBBBB", header)
    formats = {0: (1, (1, 2, 4, 8, 16)), 2: (3, (8, 16)), 3: (1, (1, 2, 4, 8)),
               4: (2, (8, 16)), 6: (4, (8, 16))}
    channels, depths = formats.get(color_type, (0, ()))
    if not (0 < width <= MAX_ICON_SIDE and 0 < height <= MAX_ICON_SIDE):
        raise game_names.SourceError("PNG dimensions must be within 1–%d pixels" % MAX_ICON_SIDE)
    if depth not in depths or compression != 0 or filter_method != 0 or interlace not in (0, 1):
        raise game_names.SourceError("invalid PNG image header")

    compressed = bytearray()
    palette_entries = 0
    seen_transparency = seen_data = data_ended = False
    for kind, payload in chunks:
        if kind == b"IDAT":
            if data_ended or (color_type == 3 and not palette_entries):
                raise game_names.SourceError("invalid PNG IDAT order")
            seen_data = True
            compressed.extend(payload)
        elif kind == b"PLTE":
            limit = 1 << depth if color_type == 3 else 256
            if (palette_entries or seen_transparency or seen_data or color_type in (0, 4)
                    or not 0 < len(payload) <= 3 * limit or len(payload) % 3):
                raise game_names.SourceError("invalid PNG palette")
            palette_entries = len(payload) // 3
        elif kind == b"tRNS":
            if seen_transparency or seen_data:
                raise game_names.SourceError("invalid PNG tRNS order")
            if color_type == 3:
                valid_length = 0 < len(payload) <= palette_entries
            else:
                valid_length = len(payload) == {0: 2, 2: 6}.get(color_type)
            if not valid_length:
                raise game_names.SourceError("invalid PNG tRNS for its color type or palette")
            seen_transparency = True
        elif kind == b"IEND":
            _check_png_pixels(compressed, _png_scanline_groups(width, height, channels * depth, interlace))
            return width, height
        elif kind[:1].isupper():
            raise game_names.SourceError("unexpected PNG critical chunk: %s" % kind.decode("ascii"))
        elif seen_data:
            data_ended = True
    raise game_names.SourceError("missing or truncated PNG IEND")


def with_icons(rows, icons):
    """The rows with each icon's size, byte count and digest, in the manifest's field order."""
    out = []
    for row in rows:
        body = icons[row["icon_id"]]
        width, height = png_size(body)
        ordered = {field: row[field] for field in ("key", "status_ids", "icon_id", "file",
                                                     "source_path")}
        ordered.update({"width": width, "height": height, "bytes": len(body),
                        "sha256": hashlib.sha256(body).hexdigest(),
                        "names": row["names"], "zh_hant_source": row["zh_hant_source"]})
        if row.get("left_out_names"):
            ordered["left_out_names"] = row["left_out_names"]
        out.append(ordered)
    return out


def build_header(data_version, fetched_at, xivapi, cn, tc, fallback):
    """The manifest's fields before `rows`. `xivapi` is generate.py's XIVAPI record."""
    return {
        "source": xivapi["url"] + "/api/sheet/" + SHEET,
        "note": NOTE,
        "data_version": data_version,
        "provenance": {
            "fetched_at_utc": fetched_at,
            "generator": GENERATOR,
            "xivapi": xivapi,
            "datamining_cn": cn,
            "datamining_tc": tc,
            "zh_hant_fallback": fallback,
        },
    }


# --------------------------------------------------------------------------- output


def dump(value):
    return json.dumps(value, ensure_ascii=False)


def render_manifest(header, rows):
    """indent=2 JSON with each list and each names entry kept on one line, for short diffs."""
    lines = ["{"]
    for field, value in header.items():
        text = json.dumps(value, ensure_ascii=False, indent=2).replace("\n", "\n  ")
        lines.append("  %s: %s," % (dump(field), text))
    lines.append('  "rows": [')
    for index, row in enumerate(rows):
        lines.append("    {")
        fields = []
        for field, value in row.items():
            if isinstance(value, dict):
                inner = ",\n".join("        %s: %s" % (dump(k), dump(v)) for k, v in value.items())
                fields.append("      %s: {\n%s\n      }" % (dump(field), inner))
            else:
                fields.append("      %s: %s" % (dump(field), dump(value)))
        lines.append(",\n".join(fields))
        lines.append("    }" + ("," if index < len(rows) - 1 else ""))
    lines.append("  ]")
    lines.append("}")
    return "\n".join(lines) + "\n"


def print_table(rows, out=None):
    """One line per status: key, icon, the four names, zh-Hant source and status ids.

    Written as UTF-8 to the console, whose own code page may lack the Japanese names.
    """
    wrapper = None
    if out is None and hasattr(sys.stdout, "buffer"):
        sys.stdout.flush()
        wrapper = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", newline="\n")
    stream = wrapper or out or sys.stdout
    for row in rows:
        names = row["names"]
        stream.write("%-28s %7d  %-14s %-14s %-26s %-18s %-6s %s\n" % (
            row["key"], row["icon_id"], "/".join(names["zh-Hans"]), "/".join(names["zh-Hant"]),
            "/".join(names["en"]), "/".join(names["ja"]), row["zh_hant_source"],
            row["status_ids"]))
    stream.flush()
    if wrapper is not None:
        wrapper.detach()


def write_outputs(icon_root, header, rows, icons):
    """Write the icons and the manifest; stale icon_*.png files go. Returns the manifest path.

    Called only once every download has succeeded. The manifest is checked to parse back to the
    same document. Every file is first written in full beside its target, so a failure while
    writing (a full disk) leaves the old icons and manifest as they were; then the icons and the
    manifest replace their old copies together (a failure part way puts the replaced
    files back), and only then are stale icons deleted, so the manifest never names an icon that is
    gone (audit 2026-12-06, N3-4 and RV-T5).
    """
    text = render_manifest(header, rows)
    if json.loads(text) != dict(header, rows=rows):
        raise game_names.SourceError("the rendered manifest does not read back as written")
    icon_dir = os.path.join(icon_root, ICON_DIR_NAME)
    manifest = os.path.join(icon_root, MANIFEST_NAME)
    icon_files = {"icon_%d.png" % icon_id: body for icon_id, body in icons.items()}
    files = {os.path.join(icon_dir, name): body for name, body in icon_files.items()}
    files[manifest] = text.encode("utf-8")
    os.makedirs(icon_dir, exist_ok=True)
    output_files.write_files(files)
    for name in os.listdir(icon_dir):
        if re.fullmatch(r"icon_\d+\.png", name) and name not in icon_files:
            os.remove(os.path.join(icon_dir, name))
    return manifest
