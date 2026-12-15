#!/usr/bin/env python3
"""Full 1:1 PC Doki Doki Literature Club Plus (.rpa / .rpyc) Extractor,
Turkish Translator & Dual Asset Packer (CYD LittleFS + 8GB SD Card Pack).

Generates:
  1) data/            -> Built-in LittleFS (< 2.45 MB, fits stock CYD 4MB flash!)
     - ddlc/bg/*.jpg  (all 22 backgrounds & CGs, 320x240 baseline JPEG)
     - ddlc/chr/*.spr (16 core mood sprites, 4 per girl)
     - story/ddlc_tr.vns (full 1:1 PC story translated to Turkish)
  2) sd_card_pack/    -> Copy onto 8GB FAT32 SD card root:
     - ddlc/bg/*.jpg  (all 22 backgrounds & CGs)
     - ddlc/chr/*.spr (ALL ~200+ official DDLC pose/expression sprites)
     - ddlc/story/ddlc_tr.vns
     - charecterspng/NASIL_KULLANILIR.txt
"""

from __future__ import annotations

import argparse
import concurrent.futures
import io
import json
import pickle
import re
import shutil
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse
import urllib.request
import zlib
from pathlib import Path

KEY565 = 0xF81F  # Magenta transparency key


# ---------------------------------------------------------------------------
# Ren'Py AST Unpickler & RPA Reader
# ---------------------------------------------------------------------------

class DummyObj:
    def __init__(self, *args, **kwargs):
        self._args = args

    def __setstate__(self, state):
        if isinstance(state, tuple) and len(state) == 2 and isinstance(state[1], dict):
            self.__dict__.update(state[1])
        elif isinstance(state, dict):
            self.__dict__.update(state)
        elif isinstance(state, tuple) and len(state) >= 2 and isinstance(state[1], str):
            self.source = state[1]


class PyExpr(str):
    def __new__(cls, s, *args):
        return super().__new__(cls, s)


class RenpyUnpickler(pickle.Unpickler):
    def find_class(self, module, name):
        if name == "RevertableDict":
            return dict
        if name == "RevertableList":
            return list
        if name == "RevertableSet":
            return set
        if name == "PyExpr":
            return PyExpr
        if module in ("builtins", "__builtin__", "collections", "codecs"):
            return super().find_class(module, name)
        return type(name, (DummyObj,), {})


class RpaArchive:
    def __init__(self, path: Path):
        self.path = path
        self.fp = path.open("rb")
        header = self.fp.readline().decode("utf-8", errors="ignore").strip()
        parts = header.split()
        if header.startswith("RPA-3.0 "):
            self.offset = int(parts[1], 16)
            self.key = int(parts[2], 16)
        elif header.startswith("RPA-2.0 "):
            self.offset = int(parts[1], 16)
            self.key = 0
        else:
            raise ValueError(f"Unsupported RPA header in {path}: {header}")
        self.fp.seek(self.offset)
        self.index = pickle.loads(zlib.decompress(self.fp.read()))

    def read_bytes(self, rel_name: str) -> bytes | None:
        cands = [rel_name]
        if rel_name.startswith("images/"):
            cands.append(rel_name[7:])
        else:
            cands.append(f"images/{rel_name}")
        key_found = next((c for c in cands if c in self.index), None)
        if not key_found:
            return None
        out = bytearray()
        for entry in self.index[key_found]:
            if len(entry) == 2:
                eo, el = entry
                pref = b""
            else:
                eo, el, pref = entry
            if self.key:
                eo ^= self.key
                el ^= self.key
            if isinstance(pref, str):
                pref = pref.encode("latin1")
            self.fp.seek(eo)
            if pref:
                out.extend(pref)
            out.extend(self.fp.read(el - len(pref)))
        return bytes(out)

    def read_rpyc_ast(self, rel_name: str) -> list:
        raw = self.read_bytes(rel_name)
        if not raw or not raw.startswith(b"RENPY RPC2"):
            return []
        _, start, length = struct.unpack("<III", raw[10:22])
        data = zlib.decompress(raw[start : start + length])
        return RenpyUnpickler(io.BytesIO(data)).load()[1]

    def close(self):
        self.fp.close()


# ---------------------------------------------------------------------------
# Sprite & Background Conversion
# ---------------------------------------------------------------------------

def _crop_and_pack_spr(rgba_bytes: bytes, raw_w: int, raw_h: int, out_path: Path) -> bool:
    min_x, max_x = raw_w, -1
    min_y, max_y = raw_h, -1

    stride = raw_w * 4
    for y in range(raw_h):
        row = rgba_bytes[y * stride : (y + 1) * stride]
        if max(row[3::4]) < 110:
            continue
        if y < min_y:
            min_y = y
        if y > max_y:
            max_y = y
        for x in range(raw_w):
            if row[x * 4 + 3] >= 110:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x

    if max_x < min_x or max_y < min_y:
        return False

    bottom_y = (raw_h - 1) if max_y >= (raw_h - 4) else max_y
    crop_w = max_x - min_x + 1
    if crop_w > 320:
        excess = crop_w - 320
        min_x += excess // 2
        max_x = min_x + 319
        crop_w = 320
    crop_h = bottom_y - min_y + 1
    if crop_h > 240:
        min_y = bottom_y - 239
        crop_h = 240

    out_path.parent.mkdir(parents=True, exist_ok=True)
    buf = bytearray(struct.pack("<HHH", crop_w, crop_h, KEY565))
    pack_h = struct.Struct("<H").pack

    for y in range(min_y, bottom_y + 1):
        row_off = y * stride
        for x in range(min_x, max_x + 1):
            p = row_off + x * 4
            if rgba_bytes[p + 3] < 110:
                px = KEY565
            else:
                r, g, b = rgba_bytes[p], rgba_bytes[p + 1], rgba_bytes[p + 2]
                px = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
                if px == KEY565:
                    px ^= 0x0020
            buf.extend(pack_h(px))

    out_path.write_bytes(buf)
    return True


def _run_ffmpeg(cmd: list[str]) -> bool:
    res = subprocess.run(cmd, check=False, capture_output=True)
    return res.returncode == 0


def build_all_backgrounds(img_root: Path, out_dirs: list[Path]) -> int:
    base_vf = "scale=320:240:force_original_aspect_ratio=increase,crop=320:240"

    simple_bgs = {
        "club":           "images/bg/club.png",
        "club_day2":      "images/bg/club-skill.png",
        "street":         "images/bg/residential.png",
        "corridor":       "images/bg/corridor.png",
        "bedroom":        "images/bg/bedroom.png",
        "sayori_bedroom": "images/bg/sayori_bedroom.png",
        "house":          "images/bg/house.png",
        "class":          "images/bg/class.png",
        "kitchen":        "images/bg/kitchen.png",
        "closet":         "images/bg/closet.png",
        "bsod":           "images/bg/bsod.png",
        "s_cg1":          "images/cg/s_cg1.png",
        "s_cg2":          "images/cg/s_cg2_base1.png",
        "s_cg3":          "images/cg/s_cg3.png",
        "n_cg3":          "images/cg/n_cg3_base.png",
        "y_cg1":          "images/cg/y_cg1_base.png",
        "y_cg2":          "images/cg/y_cg2.png",
        "y_cg3":          "images/cg/y_cg3_base.png",
    }

    primary_dir = out_dirs[0]
    primary_dir.mkdir(parents=True, exist_ok=True)
    ok_count = 0

    for name, rel in simple_bgs.items():
        src = img_root / rel
        if not src.exists():
            continue
        dst = primary_dir / f"{name}.jpg"
        if _run_ffmpeg([
            "ffmpeg", "-y", "-loglevel", "error", "-i", str(src),
            "-vf", base_vf, "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
        ]):
            ok_count += 1

    # club_evening: warm sunset color grade on club.png
    club_src = img_root / "images/bg/club.png"
    if club_src.exists():
        dst = primary_dir / "club_evening.jpg"
        vf = (
            f"{base_vf},"
            "colorbalance=rs=0.22:gs=-0.04:bs=-0.22:rm=0.18:bm=-0.18,"
            "eq=brightness=-0.04:saturation=1.15"
        )
        if _run_ffmpeg([
            "ffmpeg", "-y", "-loglevel", "error", "-i", str(club_src),
            "-vf", vf, "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
        ]):
            ok_count += 1

    # space: Monika Act 3 room with cosmic mask behind transparent windows
    room_src = img_root / "images/cg/monika/monika_room.png"
    mask_src = img_root / "images/cg/monika/mask.png"
    if room_src.exists() and mask_src.exists():
        dst = primary_dir / "space.jpg"
        fc = (
            "[1:v]scale=1920:1080[msk];"
            "[0:v][msk]overlay=0:0:format=auto[bg1];"
            f"[bg1][2:v]overlay=0:0:format=auto,{base_vf}"
        )
        if _run_ffmpeg([
            "ffmpeg", "-y", "-loglevel", "error",
            "-f", "lavfi", "-i", "color=c=#18102a:s=1920x1080:d=1",
            "-i", str(mask_src), "-i", str(room_src),
            "-filter_complex", fc, "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
        ]):
            ok_count += 1

    # Composite CGs with transparent foreground over bg
    for cname, bg_rel, fg_rel in [
        ("n_cg1", "images/cg/n_cg1_bg.png", "images/cg/n_cg1_base.png"),
        ("n_cg2", "images/cg/n_cg2_bg.png", "images/cg/n_cg2_base.png"),
    ]:
        bg_p, fg_p = img_root / bg_rel, img_root / fg_rel
        if bg_p.exists() and fg_p.exists():
            dst = primary_dir / f"{cname}.jpg"
            if _run_ffmpeg([
                "ffmpeg", "-y", "-loglevel", "error",
                "-i", str(bg_p), "-i", str(fg_p),
                "-filter_complex", f"[0:v][1:v]overlay=0:0:format=auto,{base_vf}",
                "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
            ]):
                ok_count += 1

    for extra_dir in out_dirs[1:]:
        extra_dir.mkdir(parents=True, exist_ok=True)
        for jpg in primary_dir.glob("*.jpg"):
            shutil.copy2(jpg, extra_dir / jpg.name)

    return ok_count


def build_one_sprite(img_root: Path, layers: list[str], dst: Path, height: int = 220) -> bool:
    paths = [img_root / l for l in layers]
    if not paths or not all(p.exists() for p in paths):
        return False

    with tempfile.NamedTemporaryFile(suffix=".raw") as tmp:
        cmd = ["ffmpeg", "-y", "-loglevel", "error"]
        for p in paths:
            cmd.extend(["-i", str(p)])
        if len(paths) == 1:
            cmd.extend(["-vf", f"scale=-1:{height}:flags=lanczos"])
        elif len(paths) == 2:
            cmd.extend([
                "-filter_complex",
                f"[0:v][1:v]overlay=0:0:format=auto,scale=-1:{height}:flags=lanczos",
            ])
        elif len(paths) == 3:
            cmd.extend([
                "-filter_complex",
                f"[0:v][1:v]overlay=0:0:format=auto[b];[b][2:v]overlay=0:0:format=auto,scale=-1:{height}:flags=lanczos",
            ])
        else:
            # Chain overlays generically if >3 layers
            fc_parts = ["[0:v][1:v]overlay=0:0:format=auto[b1]"]
            for idx in range(2, len(paths)):
                prev = f"b{idx - 1}"
                nxt = f"b{idx}"
                if idx == len(paths) - 1:
                    fc_parts.append(f"[{prev}][{idx}:v]overlay=0:0:format=auto,scale=-1:{height}:flags=lanczos")
                else:
                    fc_parts.append(f"[{prev}][{idx}:v]overlay=0:0:format=auto[{nxt}]")
            cmd.extend(["-filter_complex", ";".join(fc_parts)])

        cmd.extend(["-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgba", tmp.name])
        if not _run_ffmpeg(cmd):
            return False
        raw = Path(tmp.name).read_bytes()
        raw_w = len(raw) // (4 * height)
        if raw_w <= 0:
            return False
        return _crop_and_pack_spr(raw, raw_w, height, dst)


# ---------------------------------------------------------------------------
# AST -> VNS Compiler
# ---------------------------------------------------------------------------

CORE_RECIPES = {
    "sayori_happy":     ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/a.png"],
    "sayori_shy":       ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/q.png"],
    "sayori_sad":       ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/u.png"],
    "sayori_creepy":    ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/w.png"],
    "natsuki_happy":    ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/a.png"],
    "natsuki_shy":      ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/s.png"],
    "natsuki_shocked":  ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/o.png"],
    "natsuki_creepy":   ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/ghost1.png"],
    "yuri_happy":       ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/a.png"],
    "yuri_shy":         ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/q.png"],
    "yuri_sad":         ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/v.png"],
    "yuri_creepy":      ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/y2.png"],
    "monika_happy":     ["images/monika/1l.png", "images/monika/1r.png", "images/monika/a.png"],
    "monika_shocked":   ["images/monika/1l.png", "images/monika/1r.png", "images/monika/p.png"],
    "monika_sad":       ["images/monika/1l.png", "images/monika/1r.png", "images/monika/g.png"],
    "monika_creepy":    ["images/monika/g1.png"],
}

WHO_MAP = {
    "s":  "Sayori",
    "n":  "Natsuki",
    "y":  "Yuri",
    "m":  "Monika",
    "mc": "Ben",
    "ny": "Natsuki & Yuri",
    "None": "-",
}

BG_MAP = {
    "bg club_day":        "club",
    "bg club_day2":       "club_evening",
    "bg club":            "club",
    "bg club_morning":    "club",
    "bg residential_day": "street",
    "bg corridor":        "corridor",
    "bg bedroom":         "bedroom",
    "bg sayori_bedroom":  "sayori_bedroom",
    "bedroom":            "bedroom",
    "bg house":           "house",
    "bg class_day":       "class",
    "bg kitchen":         "kitchen",
    "bg closet":          "closet",
    "bsod":               "bsod",
    "black":              "black",
    "white":              "white",
    "s_cg1":              "s_cg1",
    "s_cg2_base1":        "s_cg2",
    "s_cg2_base2":        "s_cg2",
    "s_cg3":              "s_cg3",
    "n_cg1_bg":           "n_cg1",
    "n_cg1_base":         "n_cg1",
    "n_cg2_bg":           "n_cg2",
    "n_cg2_base":         "n_cg2",
    "n_cg3_base":         "n_cg3",
    "y_cg1_base":         "y_cg1",
    "y_cg2_bg":           "y_cg2",
    "y_cg3_base":         "y_cg3",
    "monika_room":        "space",
    "monika_bg":          "space",
    "monika_bg_highlight":"space",
}

MUSIC_MAP = {
    "t1":   "main",
    "t2":   "ohayou",
    "t3":   "club",
    "t4":   "poem",
    "t5":   "club",
    "t6":   "tension",
    "t6s":  "tension",
    "t6r":  "tension",
    "t7":   "tension",
    "t9":   "tension",
    "t10":  "tension",
    "t8":   "horror",
    "t6g":  "horror",
    "g1":   "horror",
    "hb":   "horror",
    "m1":   "monika",
    "td":   "monika",
    "mend": "reality",
}


def infer_mood(char: str, pose: str) -> str:
    p = pose.lower()
    if any(k in p for k in ("y1", "y2", "y3", "y4", "y5", "y6", "y7", "glitch", "ghost", "scream", "vomit", "g1", "g2", "g3", "g4")):
        return "creepy"
    if char == "sayori" and p.endswith("w"):
        return "creepy"
    if p.endswith(("o", "p")) or p in ("3c", "4p", "4o", "1p"):
        return "shocked"
    if p.endswith(("g", "h", "i", "j", "k", "u", "v")):
        return "sad"
    if p.endswith(("b", "e", "f", "l", "m", "n", "q", "s", "t", "1t", "2t")):
        return "shy"
    return "happy"


def infer_pos(transforms: list) -> str:
    for t in transforms or []:
        ts = str(t)
        if ts in ("thide", "lhide", "ihide", "s11hide"):
            return "HIDE"
        if ts in ("t21", "t31", "t41", "f21", "f31", "l21", "l31", "l41", "s21", "s31", "s41", "l11"):
            return "left"
        if ts in ("t22", "t33", "t44", "f22", "f33", "r22", "r33", "r44", "s22", "s33", "s44"):
            return "right"
    return "center"


def clean_renpy_text(s: str) -> str:
    s = s.replace("\\n", " ").replace("\n", " ")
    s = re.sub(r"\{[^}]*\}", "", s)
    s = s.replace("[player]", "Oyuncu").replace("[currentuser]", "Oyuncu")
    s = re.sub(r"\[[^\]]*gtext[^\]]*\]", "###GLITCH###", s)
    s = re.sub(r"\[[^\]]+\]", "", s)
    s = s.replace("|", "/").replace('"', "'")
    s = re.sub(r"\s+", " ", s).strip()
    return s


def split_for_dialog_box(text: str, max_len: int = 192) -> list[str]:
    if len(text) <= max_len:
        return [text]
    chunks: list[str] = []
    cur = text
    while len(cur) > max_len:
        cut = -1
        for sep in (". ", "! ", "? ", ", ", " "):
            pos = cur.rfind(sep, 40, max_len)
            if pos > cut:
                cut = pos + (0 if sep == " " else 1)
        if cut <= 20:
            cut = max_len
        chunks.append(cur[:cut].strip())
        cur = cur[cut:].strip()
    if cur:
        chunks.append(cur)
    return chunks


class StoryCompiler:
    def __init__(self, labels: dict[str, list], recipes: dict[str, list[str]]):
        self.labels = labels
        self.recipes = recipes
        self.ops: list[tuple] = []
        self.en_strings: set[str] = set()
        self.used_poses: set[tuple[str, str]] = set()
        self.last_pose: dict[str, str] = {}
        self.menu_seq = 0
        self.call_stack: set[str] = set()
        self.emitted_labels: set[str] = set()

    def emit_raw(self, line: str):
        self.ops.append(("RAW", line))

    def emit_label(self, name: str):
        self.emitted_labels.add(name)
        self.ops.append(("RAW", f"LABEL {name}"))

    def emit_say(self, speaker: str, en_text: str):
        txt = clean_renpy_text(en_text)
        if not txt:
            return
        self.en_strings.add(txt)
        self.ops.append(("SAY", speaker, txt))

    def compile_block(self, nodes: list, inline_stop_labels: set[str] | None = None):
        if not isinstance(nodes, list):
            return
        for n in nodes:
            if not isinstance(n, DummyObj):
                continue
            t = type(n).__name__
            d = n.__dict__

            if t == "Say":
                who_key = str(d.get("who"))
                speaker = WHO_MAP.get(who_key, who_key.capitalize() if who_key != "None" else "-")
                self.emit_say(speaker, str(d.get("what", "")))

            elif t == "Scene":
                im = d.get("imspec")
                if im and im[0]:
                    key = " ".join(str(x) for x in im[0])
                    bg = BG_MAP.get(key)
                    if not bg and key.startswith("bg "):
                        bg = BG_MAP.get(key.split()[-1])
                    if not bg and "monika" in key:
                        bg = "space"
                    if bg:
                        self.emit_raw("CLEAR")
                        self.emit_raw(f"BG {bg}")
                        if bg == "space":
                            self.emit_raw("MOOD space")
                        elif bg == "black":
                            self.emit_raw("MOOD dark")

            elif t == "Show":
                im = d.get("imspec")
                if not im or not im[0]:
                    continue
                parts = [str(x) for x in im[0]]
                ch = parts[0]
                if ch in ("sayori", "natsuki", "yuri", "monika"):
                    pos = infer_pos(im[3] if len(im) > 3 else [])
                    if pos == "HIDE":
                        self.emit_raw(f"HIDE {ch}")
                        continue
                    pose = None
                    if len(parts) >= 2:
                        cand = parts[1]
                        if f"{ch}_{cand}" in self.recipes:
                            pose = cand
                        elif f"{ch}_{cand}a" in self.recipes:
                            pose = f"{cand}a"
                        else:
                            pose = cand
                    if not pose:
                        pose = self.last_pose.get(ch, "1a")
                    self.last_pose[ch] = pose
                    mood = infer_mood(ch, pose)
                    exact_key = f"{ch}_{pose}"
                    if exact_key in self.recipes:
                        self.used_poses.add((ch, pose))
                        expr_arg = f"{pose}:{mood}"
                    else:
                        expr_arg = mood
                    self.emit_raw(f"SHOW {ch} {expr_arg} {pos}")
                else:
                    key = " ".join(parts)
                    bg = BG_MAP.get(key)
                    if bg:
                        self.emit_raw(f"BG {bg}")

            elif t == "Hide":
                im = d.get("imspec")
                if im and im[0]:
                    ch = str(im[0][0])
                    if ch in ("sayori", "natsuki", "yuri", "monika"):
                        self.emit_raw(f"HIDE {ch}")

            elif t == "UserStatement":
                ln = str(d.get("line", "")).strip()
                if ln.startswith("stop music"):
                    self.emit_raw("MUSIC none")
                elif ln.startswith("play music "):
                    m_tok = re.search(r"play music\s+([a-zA-Z0-9_]+)", ln)
                    if m_tok and m_tok.group(1) in MUSIC_MAP:
                        tr = MUSIC_MAP[m_tok.group(1)]
                        self.emit_raw(f"MUSIC {tr}")
                    elif "9g.ogg" in ln or "g1" in ln or "g2" in ln:
                        self.emit_raw("MUSIC horror")
                    elif "9.ogg" in ln:
                        self.emit_raw("MUSIC tension")

            elif t == "Menu":
                items = d.get("items", [])
                clickable: list[tuple[str, list]] = []
                for it in items:
                    if not isinstance(it, tuple) or len(it) < 3:
                        continue
                    cap = clean_renpy_text(str(it[0]))
                    blk = it[2]
                    if blk is None:
                        if cap:
                            self.emit_say("-", cap)
                    elif isinstance(blk, list) and cap:
                        clickable.append((cap, blk))

                if len(clickable) == 1:
                    self.compile_block(clickable[0][1], inline_stop_labels)
                elif len(clickable) > 1:
                    clickable = clickable[:4]
                    self.menu_seq += 1
                    mid = self.menu_seq
                    merge_lbl = f"_m_{mid}_end"
                    branch_entries = []
                    for bi, (cap, blk) in enumerate(clickable):
                        blbl = f"_m_{mid}_{bi}"
                        self.en_strings.add(cap)
                        branch_entries.append((blbl, cap, blk))
                    self.ops.append(("CHOICE", [(b[0], b[1]) for b in branch_entries]))
                    for blbl, _, blk in branch_entries:
                        self.emit_label(blbl)
                        self.compile_block(blk, inline_stop_labels)
                        self.emit_raw(f"JUMP {merge_lbl}")
                    self.emit_label(merge_lbl)

            elif t == "Call":
                tgt = str(d.get("label", ""))
                if tgt in ("updateconsole", "hideconsole", "showpoem", "poem"):
                    continue
                if tgt in self.labels and tgt not in self.call_stack:
                    self.call_stack.add(tgt)
                    self.compile_block(self.labels[tgt], inline_stop_labels)
                    self.call_stack.discard(tgt)

            elif t == "Jump":
                tgt = str(d.get("target", ""))
                if tgt in ("ch30_main2", "ch30_end_2") and tgt in self.labels and tgt not in self.call_stack:
                    self.call_stack.add(tgt)
                    self.compile_block(self.labels[tgt], inline_stop_labels)
                    self.call_stack.discard(tgt)
                elif inline_stop_labels and tgt in inline_stop_labels:
                    self.emit_raw(f"JUMP {tgt}")

            elif t == "If":
                entries = d.get("entries", [])
                for cond, blk in entries:
                    cs = str(cond)
                    if any(skip in cs for skip in (
                        "config.developer", "renpy.variant", "persistent.demo",
                        "persistent.steam", "renpy.macintosh", "renpy.mobile",
                        "madechoice != \"monika\"", "persistent.clearall",
                    )):
                        continue
                    self.compile_block(blk, inline_stop_labels)
                    break

    def inline_label(self, name: str, stop_labels: set[str] | None = None):
        if name in self.labels:
            self.call_stack.add(name)
            self.compile_block(self.labels[name], stop_labels)
            self.call_stack.discard(name)

    def build_full_story(self, lang: str = "en"):
        # -------------------- ACT 1 --------------------
        self.emit_label("start")
        self.emit_raw("SET_ACT 1")
        self.emit_raw("RESTORE_CHR all")
        self.emit_raw("GLITCH 0")
        self.emit_raw("MOOD sayori")

        self.inline_label("ch0_main")
        self.emit_raw("POEM")

        self.inline_label("ch1_main")
        self.emit_raw("JUMP_BEST act1_excl1_s act1_excl1_n act1_excl1_y")

        for lbl, target in [
            ("act1_excl1_s", "sayori_exclusive_1"),
            ("act1_excl1_n", "natsuki_exclusive_1"),
            ("act1_excl1_y", "yuri_exclusive_1"),
        ]:
            self.emit_label(lbl)
            self.inline_label(target)
            self.emit_raw("JUMP act1_after_excl1")

        self.emit_label("act1_after_excl1")
        self.inline_label("ch1_m_start")
        self.emit_raw("JUMP_BEST act1_pr1_s act1_pr1_n act1_pr1_y")
        for lbl, target in [
            ("act1_pr1_s", "ch1_s_good"),
            ("act1_pr1_n", "ch1_n_good"),
            ("act1_pr1_y", "ch1_y_good"),
        ]:
            self.emit_label(lbl)
            self.inline_label(target)
            self.emit_raw("JUMP act1_ch1_end")

        self.emit_label("act1_ch1_end")
        self.inline_label("ch1_end")
        self.emit_raw("POEM")

        self.inline_label("ch2_main")
        self.emit_raw("JUMP_BEST act1_excl2_s act1_excl2_n act1_excl2_y")
        for lbl, target in [
            ("act1_excl2_s", "sayori_exclusive_2"),
            ("act1_excl2_n", "natsuki_exclusive_2"),
            ("act1_excl2_y", "yuri_exclusive_2"),
        ]:
            self.emit_label(lbl)
            self.inline_label(target)
            self.emit_raw("JUMP act1_after_excl2")

        self.emit_label("act1_after_excl2")
        self.inline_label("ch2_m_start")
        self.emit_raw("JUMP_BEST act1_pr2_s act1_pr2_n act1_pr2_y")
        for lbl, target in [
            ("act1_pr2_s", "ch2_s_good"),
            ("act1_pr2_n", "ch2_n_good"),
            ("act1_pr2_y", "ch2_y_good"),
        ]:
            self.emit_label(lbl)
            self.inline_label(target)
            self.emit_raw("JUMP act1_ch2_end")

        self.emit_label("act1_ch2_end")
        self.inline_label("ch2_end")
        self.emit_raw("POEM")

        # Ch3 branches based on poem winner
        self.emit_raw("JUMP_BEST ch3_start_none ch3_start_natsuki ch3_start_yuri")
        for lbl in ("ch3_start_none", "ch3_start_natsuki", "ch3_start_yuri"):
            self.emit_label(lbl)
            self.inline_label(lbl)
            self.emit_raw("JUMP act1_after_ch3")

        self.emit_label("act1_after_ch3")
        self.inline_label("ch3_end")

        # Ch4 + Sayori bedroom Ch5 + Sayori deletion
        self.emit_raw("JUMP_BEST ch4_excl_y ch4_excl_n ch4_excl_y")
        self.emit_label("ch4_excl_n")
        self.inline_label("ch4_exclusive_natsuki")
        self.emit_raw("JUMP act1_ch4_end")
        self.emit_label("ch4_excl_y")
        self.inline_label("ch4_exclusive_yuri")
        self.emit_raw("JUMP act1_ch4_end")

        self.emit_label("act1_ch4_end")
        self.inline_label("ch4_end")

        self.emit_raw("SET_ACT 1")
        self.inline_label("ch5_main")
        self.emit_raw("SFX glitch")
        self.emit_raw("MOOD glitch")
        self.emit_raw("GLITCH 80")
        self.emit_raw("SHAKE 16 8")
        self.emit_raw("FLASH red 6")
        self.emit_raw("DEL_CHR sayori")
        self.emit_raw("WAIT 700")
        self.emit_raw("GLITCH 0")

        # -------------------- ACT 2 --------------------
        self.emit_raw("SET_ACT 2")
        self.emit_raw("MOOD glitch")
        self.inline_label("ch10_main")
        self.inline_label("ch20_main")
        self.emit_raw("POEM")

        self.inline_label("ch21_main")
        self.emit_raw("JUMP_BEST act2_excl1_y act2_excl1_n act2_excl1_y")
        self.emit_label("act2_excl1_n")
        self.inline_label("natsuki_exclusive2_1")
        self.emit_raw("JUMP act2_after1")
        self.emit_label("act2_excl1_y")
        self.inline_label("yuri_exclusive2_1")
        self.emit_raw("JUMP act2_after1")

        self.emit_label("act2_after1")
        self.inline_label("ch21_m_start")
        self.emit_raw("JUMP_BEST act2_pr1_y act2_pr1_n act2_pr1_y")
        self.emit_label("act2_pr1_n")
        self.inline_label("ch21_n_good")
        self.emit_raw("JUMP act2_ch21_end")
        self.emit_label("act2_pr1_y")
        self.inline_label("ch21_y_good")
        self.emit_raw("JUMP act2_ch21_end")

        self.emit_label("act2_ch21_end")
        self.inline_label("ch21_end")
        self.emit_raw("POEM")

        self.inline_label("ch22_main")
        self.emit_raw("JUMP_BEST act2_excl2_y act2_excl2_n act2_excl2_y")
        self.emit_label("act2_excl2_n")
        self.inline_label("ch22_n_good")
        self.emit_raw("JUMP act2_ch22_end")
        self.emit_label("act2_excl2_y")
        self.inline_label("yuri_exclusive2_2")
        self.inline_label("ch22_y_good")
        self.emit_raw("JUMP act2_ch22_end")

        self.emit_label("act2_ch22_end")
        self.inline_label("ch22_end")
        self.emit_raw("POEM")

        self.inline_label("ch23_main")
        self.inline_label("ch23_end")
        self.emit_raw("SFX glitch")
        self.emit_raw("FLASH red 5")
        self.emit_raw("DEL_CHR yuri")
        self.emit_raw("DEL_CHR natsuki")
        self.emit_raw("WAIT 600")

        # -------------------- ACT 3 (Just Monika) --------------------
        self.emit_raw("SET_ACT 3")
        self.emit_raw("CLEAR")
        self.emit_raw("BG space")
        self.emit_raw("MUSIC monika")
        self.emit_raw("MOOD space")
        self.emit_raw("SHOW monika 5:happy center")
        self.inline_label("ch30_main")

        self.emit_label("act3_loop")
        self.emit_raw("IF_CHR monika act3_talk act3_deleted")

        self.emit_label("act3_talk")
        self.emit_raw("BG space")
        self.emit_raw("SHOW monika 5:happy center")
        self.emit_raw("MOOD space")
        for topic_i in range(1, 16):
            tlbl = f"ch30_{topic_i}"
            if tlbl in self.labels:
                self.inline_label(tlbl)
        self.emit_say("Monika", "If you really want to delete me, open Files from the Menu and delete monika.chr... But you would never do that, right?")
        self.emit_raw("FLASH pink 3")
        self.emit_raw("JUMP act3_loop")

        self.emit_label("act3_deleted")
        self.emit_raw("SET_ACT 4")
        self.emit_raw("BG space")
        self.emit_raw("MUSIC horror")
        self.emit_raw("MOOD glitch")
        self.emit_raw("GLITCH 75")
        self.emit_raw("SHAKE 12 6")
        self.emit_raw("FLASH red 5")
        self.inline_label("ch30_endb")
        self.emit_raw("GLITCH 0")
        self.emit_raw("WAIT 700")

        # -------------------- ACT 4 --------------------
        self.emit_raw("RESTORE_CHR sayori")
        self.emit_raw("RESTORE_CHR natsuki")
        self.emit_raw("RESTORE_CHR yuri")
        self.inline_label("ch40_main")
        self.emit_raw("CLEAR")
        self.emit_raw("BG space")
        self.emit_raw("MUSIC reality")
        self.emit_raw("MOOD monika")
        self.emit_say("Monika", "Every day, I imagine a future where I can be with you...")
        if lang == "tr":
            self.emit_raw("ENDING Son - Sadece Monika | Tum 4 Perdeyi (1:1 Orijinal PC Senaryosu) Bitirdin!\\nSenin Gercegin (Your Reality) buzzer ile caliyor.\\nSifirlamak icin ekrana dokun veya BOOT tusuna bas.")
        else:
            self.emit_raw("ENDING The End - Just Monika | You completed all 4 Acts!\\nYour Reality is playing on the buzzer.\\nTap screen or press BOOT to reset.")


# ---------------------------------------------------------------------------
# Batch Turkish Translator with Persistent Cache
# ---------------------------------------------------------------------------

def _translate_google_raw(query: str) -> str:
    url = (
        "https://translate.googleapis.com/translate_a/single"
        "?client=gtx&sl=en&tl=tr&dt=t&q=" + urllib.parse.quote(query)
    )
    req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
    with urllib.request.urlopen(req, timeout=15) as r:
        data = json.loads(r.read().decode("utf-8"))
    return "".join(seg[0] for seg in data[0] if seg and seg[0])


def translate_batch(batch: list[str]) -> dict[str, str]:
    if not batch:
        return {}
    marked = "\n".join(f"<<<{i}>>> {s}" for i, s in enumerate(batch))
    for attempt in range(4):
        try:
            out = _translate_google_raw(marked)
            # Parse markers back out
            parts = re.split(r"<<<\s*(\d+)\s*>>>", out)
            if len(parts) >= 3:
                res: dict[str, str] = {}
                for k in range(1, len(parts) - 1, 2):
                    idx = int(parts[k])
                    if 0 <= idx < len(batch):
                        val = parts[k + 1].strip()
                        val = val.replace("\n", " ").replace("|", "/")
                        val = re.sub(r"<<<\s*\d+\s*>>>", "", val).strip()
                        if val:
                            res[batch[idx]] = val
                if len(res) == len(batch):
                    return res
                # Translate missing individually
                for i, orig in enumerate(batch):
                    if orig not in res:
                        try:
                            one = _translate_google_raw(orig).replace("\n", " ").replace("|", "/").strip()
                            res[orig] = one if one else orig
                        except Exception:
                            res[orig] = orig
                return res
        except Exception:
            time.sleep(0.8 * (attempt + 1))

    # Fallback: single-line translate
    res = {}
    for orig in batch:
        for attempt in range(3):
            try:
                one = _translate_google_raw(orig).replace("\n", " ").replace("|", "/").strip()
                res[orig] = one if one else orig
                break
            except Exception:
                time.sleep(0.6 * (attempt + 1))
        if orig not in res:
            res[orig] = orig
    return res


def translate_all(strings: list[str], cache_path: Path) -> dict[str, str]:
    cache: dict[str, str] = {}
    if cache_path.exists():
        try:
            cache = json.loads(cache_path.read_text(encoding="utf-8"))
        except Exception:
            cache = {}

    todo = [s for s in strings if s not in cache]
    print(f"[TR] Total unique strings: {len(strings)} | Cached: {len(strings) - len(todo)} | To translate: {len(todo)}")
    if not todo:
        return cache

    batches: list[list[str]] = []
    cur: list[str] = []
    cur_len = 0
    for s in todo:
        if cur and (len(cur) >= 20 or cur_len + len(s) > 1300):
            batches.append(cur)
            cur = []
            cur_len = 0
        cur.append(s)
        cur_len += len(s) + 12
    if cur:
        batches.append(cur)

    lock = threading.Lock()
    done = 0

    def worker(b: list[str]):
        nonlocal done
        res = translate_batch(b)
        with lock:
            cache.update(res)
            done += 1
            if done % 25 == 0 or done == len(batches):
                cache_path.parent.mkdir(parents=True, exist_ok=True)
                cache_path.write_text(json.dumps(cache, ensure_ascii=False, indent=1), encoding="utf-8")
                print(f"[TR] Progress: {done}/{len(batches)} batches ({len(cache)} strings cached)")

    with concurrent.futures.ThreadPoolExecutor(max_workers=3) as ex:
        list(ex.map(worker, batches))

    cache_path.write_text(json.dumps(cache, ensure_ascii=False, indent=1), encoding="utf-8")
    return cache


# ---------------------------------------------------------------------------
# Main Builder
# ---------------------------------------------------------------------------

def main() -> int:
    ap = argparse.ArgumentParser(description="Build complete 1:1 DDLC SD card pack from your own DDLC / DDLC Plus copy")
    ap.add_argument("game_dir", type=Path, help="Path to DDLC / DDLC Plus install dir (or game/ dir)")
    ap.add_argument("--project-dir", type=Path, default=Path(__file__).resolve().parent.parent)
    ap.add_argument("--lang", choices=["en", "tr"], default="en", help="Script language: en (1:1 offline) or tr (Turkish)")
    ap.add_argument("--mode", choices=["sd", "both"], default="sd", help="Output target: sd (sd_card_pack/ only) or both")
    ap.add_argument("--sd-only", action="store_true", help="Alias for --mode sd (default)")
    args = ap.parse_args()

    mode = "sd" if args.sd_only else args.mode
    if args.lang == "en":
        WHO_MAP["mc"] = "Me"

    game_dir = args.game_dir
    if (game_dir / "game").is_dir():
        game_dir = game_dir / "game"

    proj = args.project_dir
    data_dir = proj / "data"
    sd_dir = proj / "sd_card_pack"

    scr_rpa = RpaArchive(game_dir / "scripts.rpa")
    img_rpa = RpaArchive(game_dir / "images.rpa")

    try:
        # 1) Parse all 785 character sprite recipes from definitions
        recipes: dict[str, list[str]] = {}
        for fn in ("definitions.rpyc", "definitions-plus.rpyc"):
            for n in scr_rpa.read_rpyc_ast(fn):
                if type(n).__name__ == "Init":
                    for m in n.__dict__.get("block", []):
                        if type(m).__name__ == "Image":
                            imn = m.__dict__.get("imgname")
                            src = getattr(m.__dict__.get("code"), "source", "")
                            if imn and imn[0] in ("sayori", "natsuki", "yuri", "monika") and len(imn) >= 2:
                                pngs = re.findall(r'"([a-zA-Z0-9_/\-]+\.png)"', str(src))
                                if pngs:
                                    recipes[f"{imn[0]}_{imn[1]}"] = [
                                        p if p.startswith("images/") else f"images/{p}" for p in pngs
                                    ]
        print(f"[RECIPES] Parsed {len(recipes)} official sprite recipes")

        # 2) Collect all Labels recursively across all 20 story files
        story_files = [
            "script-ch0.rpyc", "script-ch1.rpyc", "script-ch2.rpyc", "script-ch3.rpyc",
            "script-ch4.rpyc", "script-ch5.rpyc", "script-ch10.rpyc",
            "script-exclusives-sayori.rpyc", "script-exclusives-natsuki.rpyc", "script-exclusives-yuri.rpyc",
            "script-poemresponses.rpyc",
            "script-ch20.rpyc", "script-ch21.rpyc", "script-ch22.rpyc", "script-ch23.rpyc",
            "script-exclusives2-natsuki.rpyc", "script-exclusives2-yuri.rpyc",
            "script-poemresponses2.rpyc",
            "script-ch30.rpyc", "script-ch40.rpyc", "epilogue.rpyc",
        ]
        all_labels: dict[str, list] = {}

        def collect_labels(nodes):
            if not isinstance(nodes, list):
                return
            for nd in nodes:
                if not isinstance(nd, DummyObj):
                    continue
                tp = type(nd).__name__
                dc = nd.__dict__
                if tp == "Label":
                    all_labels[dc.get("name")] = dc.get("block", [])
                    collect_labels(dc.get("block", []))
                elif tp == "If":
                    for _, blk in dc.get("entries", []):
                        collect_labels(blk)
                elif tp == "Menu":
                    for it in dc.get("items", []):
                        if isinstance(it, tuple) and len(it) >= 3 and isinstance(it[2], list):
                            collect_labels(it[2])

        for sf in story_files:
            collect_labels(scr_rpa.read_rpyc_ast(sf))
        print(f"[SCRIPT] Indexed {len(all_labels)} story labels from {len(story_files)} files")

        # 3) Compile full story AST
        comp = StoryCompiler(all_labels, recipes)
        comp.build_full_story(args.lang)
        print(f"[COMPILE] Ops: {len(comp.ops)} | Unique English strings: {len(comp.en_strings)} | Referenced poses: {len(comp.used_poses)}")

        # 4) Batch translate (when --lang tr) or emit direct 1:1 English (--lang en)
        if args.lang == "tr":
            cache_path = proj / "tools" / "tr_cache.json"
            tr_map = translate_all(sorted(comp.en_strings), cache_path)
        else:
            tr_map = {}

        # 5) Materialize .vns lines + wrap long dialogues + validate JUMP labels
        out_lines = [f"# Doki Doki Literature Club! - 1:1 Full Script ({args.lang.upper()})"]
        for op in comp.ops:
            if op[0] == "RAW":
                out_lines.append(op[1])
            elif op[0] == "SAY":
                _, speaker, en_txt = op
                tr_txt = tr_map.get(en_txt, en_txt)
                tr_txt = re.sub(r"<<<\s*\d+\s*>>>", "", tr_txt).replace("|", "/").replace("\n", " ").strip()
                tr_txt = re.sub(r"\s+", " ", tr_txt)
                for chunk in split_for_dialog_box(tr_txt, 192):
                    out_lines.append(f"SAY {speaker} | {chunk}")
            elif op[0] == "CHOICE":
                segs = []
                for blbl, en_cap in op[1]:
                    tr_cap = tr_map.get(en_cap, en_cap)
                    tr_cap = re.sub(r"<<<\s*\d+\s*>>>", "", tr_cap).replace("|", "/").replace(";;", ",").strip()
                    if len(tr_cap) > 40:
                        tr_cap = tr_cap[:37].rstrip() + "..."
                    segs.append(f"{blbl}|{tr_cap}")
                out_lines.append("CHOICE " + " ;; ".join(segs))

        vns_content = "\n".join(out_lines) + "\n"
        defined_labels = {ln[6:].strip() for ln in out_lines if ln.startswith("LABEL ")}
        for ln in out_lines:
            if ln.startswith("JUMP "):
                t = ln.split()[1]
                assert t in defined_labels, f"Dangling JUMP label: {t}"
            elif ln.startswith("JUMP_BEST "):
                for t in ln.split()[1:4]:
                    assert t in defined_labels, f"Dangling JUMP_BEST label: {t}"
            elif ln.startswith("IF_CHR "):
                for t in ln.split()[2:4]:
                    assert t in defined_labels, f"Dangling IF_CHR label: {t}"
            elif ln.startswith("CHOICE "):
                for seg in ln[7:].split(";;"):
                    t = seg.strip().split("|", 1)[0].strip()
                    assert t in defined_labels, f"Dangling CHOICE label: {t}"

        (sd_dir / "ddlc" / "story").mkdir(parents=True, exist_ok=True)
        (sd_dir / "ddlc" / "story" / "ddlc_tr.vns").write_text(vns_content, encoding="utf-8")
        if mode == "both":
            (data_dir / "story").mkdir(parents=True, exist_ok=True)
            (data_dir / "story" / "ddlc_tr.vns").write_text(vns_content, encoding="utf-8")
        print(f"[VNS] Wrote {len(out_lines)} lines ({len(vns_content):,} bytes), all labels verified OK!")

        # 6) Extract needed source PNGs from images.rpa into temp dir and build ALL backgrounds & sprites
        with tempfile.TemporaryDirectory() as tmp:
            tmp_root = Path(tmp)
            wanted_pngs: set[str] = {
                "images/bg/club.png", "images/bg/club-skill.png", "images/bg/residential.png",
                "images/bg/corridor.png", "images/bg/bedroom.png", "images/bg/sayori_bedroom.png",
                "images/bg/house.png", "images/bg/class.png", "images/bg/kitchen.png",
                "images/bg/closet.png", "images/bg/bsod.png",
                "images/cg/monika/monika_room.png", "images/cg/monika/mask.png",
                "images/cg/s_cg1.png", "images/cg/s_cg2_base1.png", "images/cg/s_cg3.png",
                "images/cg/n_cg1_bg.png", "images/cg/n_cg1_base.png",
                "images/cg/n_cg2_bg.png", "images/cg/n_cg2_base.png", "images/cg/n_cg3_base.png",
                "images/cg/y_cg1_base.png", "images/cg/y_cg2.png", "images/cg/y_cg3_base.png",
            }
            for layers in CORE_RECIPES.values():
                wanted_pngs.update(layers)
            for ch, pose in comp.used_poses:
                for p in recipes.get(f"{ch}_{pose}", []):
                    wanted_pngs.add(p)

            extracted = 0
            for rel in sorted(wanted_pngs):
                blob = img_rpa.read_bytes(rel)
                if blob:
                    tgt = tmp_root / rel
                    tgt.parent.mkdir(parents=True, exist_ok=True)
                    tgt.write_bytes(blob)
                    extracted += 1
            print(f"[IMG] Selectively unpacked {extracted}/{len(wanted_pngs)} source PNGs from images.rpa")

            # Backgrounds -> sd_card_pack/ddlc/bg/ (and data/ddlc/bg/ when --mode both)
            bg_targets = [sd_dir / "ddlc" / "bg"]
            if mode == "both":
                bg_targets.append(data_dir / "ddlc" / "bg")
            bg_cnt = build_all_backgrounds(tmp_root, bg_targets)
            print(f"[BG] Generated {bg_cnt} backgrounds & CGs -> {bg_targets}")

            sd_chr = sd_dir / "ddlc" / "chr"
            sd_chr.mkdir(parents=True, exist_ok=True)

            # Build 16 core sprites (into sd_card_pack/ddlc/chr/ and data/ddlc/chr/ if --mode both)
            core_out_dir = (data_dir / "ddlc" / "chr") if mode == "both" else sd_chr
            if mode == "both" and core_out_dir.exists():
                for old in core_out_dir.glob("*.spr"):
                    old.unlink()
            core_jobs = [(name, layers, core_out_dir / f"{name}.spr") for name, layers in CORE_RECIPES.items()]
            with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
                core_res = list(ex.map(lambda j: build_one_sprite(tmp_root, j[1], j[2], 220), core_jobs))
            if mode == "both":
                for spr in core_out_dir.glob("*.spr"):
                    shutil.copy2(spr, sd_chr / spr.name)
            print(f"[CHR-CORE] Built {sum(core_res)}/{len(core_jobs)} core sprites -> {core_out_dir}")

            # Build ALL referenced pose sprites into sd_card_pack/ddlc/chr/
            sd_jobs = []
            for ch, pose in sorted(comp.used_poses):
                key = f"{ch}_{pose}"
                layers = recipes.get(key)
                if layers:
                    sd_jobs.append((key, layers, sd_chr / f"{key}.spr"))
            with concurrent.futures.ThreadPoolExecutor(max_workers=6) as ex:
                sd_res = list(ex.map(lambda j: build_one_sprite(tmp_root, j[1], j[2], 220), sd_jobs))
            print(f"[CHR-SD] Built {sum(sd_res)}/{len(sd_jobs)} full pose sprites -> sd_card_pack/ddlc/chr/")

        # 7) Write SD /charecterspng/ Turkish usage guide
        mod_dir = sd_dir / "charecterspng"
        mod_dir.mkdir(parents=True, exist_ok=True)
        (mod_dir / "NASIL_KULLANILIR.txt").write_text(
            "Doki Doki Literature Club ESP32 - Ozel Karakter Mod Klasoru\n"
            "=========================================================\n\n"
            "Bu klasore attigin PNG veya JPG fotograflar otomatik olarak\n"
            "oyundaki karakterlerin yerini alir (seffaf PNG desteklenir!).\n\n"
            "Desteklenen dosya isimleri:\n"
            "  sayori.png  veya  sayori.jpg      (Sayori'nin tum ifadeleri icin)\n"
            "  natsuki.png veya  natsuki.jpg     (Natsuki'nin tum ifadeleri icin)\n"
            "  yuri.png    veya  yuri.jpg        (Yuri'nin tum ifadeleri icin)\n"
            "  monika.png  veya  monika.jpg      (Monika'nin tum ifadeleri icin)\n\n"
            "Istersen ifadeye ozel de koyabilirsin (onceliklidir):\n"
            "  sayori_happy.png, sayori_shy.png, sayori_sad.png, sayori_creepy.png\n"
            "  natsuki_happy.png, natsuki_shy.png, natsuki_shocked.png, natsuki_creepy.png\n"
            "  yuri_happy.png, yuri_shy.png, yuri_sad.png, yuri_creepy.png\n"
            "  monika_happy.png, monika_shocked.png, monika_sad.png, monika_creepy.png\n\n"
            "Not: Her boyutta PNG/JPG atabilirsin; cihaz otomatik olarak ekrana\n"
            "sigacak sekilde orantili kucultur ve tabana hizalar.\n"
            "SD kartin kok dizinine bu sd_card_pack icindeki ddlc/ ve\n"
            "charecterspng/ klasorlerini oldugu gibi kopyalaman yeterli!\n",
            encoding="utf-8",
        )

        # Print size summary
        sd_bytes = sum(f.stat().st_size for f in sd_dir.rglob("*") if f.is_file())
        print(f"[SIZE] Complete sd_card_pack/:   {sd_bytes:,} bytes ({sd_bytes / 1024 / 1024:.2f} MB)")
        if mode == "both":
            data_bytes = sum(f.stat().st_size for f in data_dir.rglob("*") if f.is_file())
            print(f"[SIZE] Built-in data/ (LittleFS): {data_bytes:,} bytes ({data_bytes / 1024 / 1024:.2f} MB)")

    finally:
        scr_rpa.close()
        img_rpa.close()

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
