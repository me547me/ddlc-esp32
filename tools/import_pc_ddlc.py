#!/usr/bin/env python3
"""PC Doki Doki Literature Club / DDLC Plus (.rpa / extracted game dir + .rpy)
importer for DDLC-ESP32S3 and DDLC-CYD.

Converts:
  - Background images -> 320x240 baseline JPEG in data/ddlc/bg/<name>.jpg
  - Character sprites -> Composited & auto-cropped RGB565 chroma-key (0xF81F)
                         .spr in data/ddlc/chr/<char>_<expr>.spr
  - Optional .rpy script lines -> data/story/ddlc_pc_tr.vns
"""

import argparse
import pickle
import re
import shutil
import struct
import subprocess
import tempfile
import zlib
from pathlib import Path

KEY565 = 0xF81F  # Magenta transparency key


def _match_rpa_key(entry_key: str, wanted: set[str]) -> bool:
    if entry_key in wanted:
        return True
    if entry_key.startswith("images/") and entry_key[7:] in wanted:
        return True
    if f"images/{entry_key}" in wanted:
        return True
    return False


def extract_rpa_selected(rpa_path: Path, rel_names: set[str], out_dir: Path) -> int:
    """Selectively extracts only requested paths from an RPA-3.0 or RPA-2.0 archive."""
    with rpa_path.open("rb") as f:
        header = f.readline().decode("utf-8", errors="ignore").strip()
        if header.startswith("RPA-3.0 "):
            parts = header.split()
            offset = int(parts[1], 16)
            key = int(parts[2], 16)
        elif header.startswith("RPA-2.0 "):
            parts = header.split()
            offset = int(parts[1], 16)
            key = 0
        else:
            raise ValueError(f"Unsupported archive format in {rpa_path}: {header}")

        f.seek(offset)
        index = pickle.loads(zlib.decompress(f.read()))
        count = 0
        for rel_name, entries in index.items():
            if not _match_rpa_key(rel_name, rel_names):
                continue
            target = out_dir / rel_name
            target.parent.mkdir(parents=True, exist_ok=True)
            data = bytearray()
            for entry in entries:
                if len(entry) == 2:
                    e_off, e_len = entry
                    prefix = b""
                else:
                    e_off, e_len, prefix = entry
                if key:
                    e_off ^= key
                    e_len ^= key
                f.seek(e_off)
                if prefix:
                    data.extend(prefix if isinstance(prefix, bytes) else prefix.encode("latin1"))
                data.extend(f.read(e_len - len(prefix)))
            target.write_bytes(data)
            count += 1
        return count


def _crop_and_pack_spr(rgba_bytes: bytes, raw_w: int, raw_h: int, out_path: Path) -> bool:
    """Auto-crops transparent margins (alpha >= 110) and packs RGB565 .spr."""
    min_x, max_x = raw_w, -1
    min_y, max_y = raw_h, -1

    for y in range(raw_h):
        row_off = y * raw_w * 4
        for x in range(raw_w):
            if rgba_bytes[row_off + x * 4 + 3] >= 110:
                if x < min_x:
                    min_x = x
                if x > max_x:
                    max_x = x
                if y < min_y:
                    min_y = y
                if y > max_y:
                    max_y = y

    if max_x < min_x or max_y < min_y:
        return False

    # Keep bottom anchored to raw_h - 1 for standing sprites, trim empty bottom only for floating sprites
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
        row_off = y * raw_w * 4
        for x in range(min_x, max_x + 1):
            p = row_off + x * 4
            a = rgba_bytes[p + 3]
            if a < 110:
                px = KEY565
            else:
                r, g, b = rgba_bytes[p], rgba_bytes[p + 1], rgba_bytes[p + 2]
                px = ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)
                if px == KEY565:
                    px ^= 0x0020
            buf.extend(pack_h(px))

    out_path.write_bytes(buf)
    return True


def _resolve_asset(root: Path, rel_path: str) -> Path | None:
    stripped = rel_path[7:] if rel_path.startswith("images/") else rel_path
    candidates = [
        root / rel_path,
        root / "images" / rel_path,
        root / stripped,
        root / "images" / stripped,
        root / "game" / rel_path,
        root / "game" / "images" / stripped,
    ]
    for c in candidates:
        if c.exists():
            return c
    return None


def _run_ffmpeg_bg(cmd: list[str]) -> bool:
    res = subprocess.run(cmd, check=False, capture_output=True, text=True)
    if res.returncode != 0:
        print(f"[BG WARN] ffmpeg failed: {res.stderr.strip()}")
        return False
    return True


def build_background(root: Path, name: str, dst: Path) -> bool:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if not shutil.which("ffmpeg"):
        return False

    base_vf = "scale=320:240:force_original_aspect_ratio=increase,crop=320:240"

    if name == "space":
        room_src = _resolve_asset(root, "images/cg/monika/monika_room.png")
        mask_src = _resolve_asset(root, "images/cg/monika/mask.png")
        if room_src and mask_src:
            fc = (
                "[1:v]scale=1920:1080[msk];"
                "[0:v][msk]overlay=0:0:format=auto[bg1];"
                "[bg1][2:v]overlay=0:0:format=auto,"
                f"{base_vf}"
            )
            return _run_ffmpeg_bg([
                "ffmpeg", "-y", "-loglevel", "error",
                "-f", "lavfi", "-i", "color=c=#18102a:s=1920x1080:d=1",
                "-i", str(mask_src),
                "-i", str(room_src),
                "-filter_complex", fc,
                "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
            ])
        if room_src:
            return _run_ffmpeg_bg([
                "ffmpeg", "-y", "-loglevel", "error",
                "-i", str(room_src),
                "-vf", base_vf,
                "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
            ])
        return False

    bg_sources = {
        "club":         ["images/bg/club.png", "images/bg/club-skill.png"],
        "club_evening": ["images/bg/club.png"],
        "bedroom":      ["images/bg/sayori_bedroom.png", "images/bg/bedroom.png"],
        "street":       ["images/bg/residential.png"],
        "corridor":     ["images/bg/corridor.png"],
    }
    src = None
    for cand in bg_sources.get(name, []):
        src = _resolve_asset(root, cand)
        if src:
            break
    if not src:
        return False

    vf = base_vf
    if name == "club_evening":
        vf = (
            f"{base_vf},"
            "colorbalance=rs=0.22:gs=-0.04:bs=-0.22:rm=0.18:bm=-0.18,"
            "eq=brightness=-0.04:saturation=1.15"
        )

    return _run_ffmpeg_bg([
        "ffmpeg", "-y", "-loglevel", "error",
        "-i", str(src),
        "-vf", vf,
        "-frames:v", "1", "-pix_fmt", "yuvj420p", "-q:v", "6", str(dst),
    ])


def build_sprite(root: Path, layers: list[str], dst: Path, target_h: int = 220) -> bool:
    if not shutil.which("ffmpeg"):
        return False

    paths: list[Path] = []
    for layer in layers:
        p = _resolve_asset(root, layer)
        if not p:
            return False
        paths.append(p)

    with tempfile.NamedTemporaryFile(suffix=".raw") as tmp:
        cmd = ["ffmpeg", "-y", "-loglevel", "error"]
        for p in paths:
            cmd.extend(["-i", str(p)])

        if len(paths) == 1:
            cmd.extend(["-vf", f"scale=-1:{target_h}:flags=lanczos"])
        elif len(paths) == 2:
            cmd.extend([
                "-filter_complex",
                f"[0:v][1:v]overlay=0:0:format=auto,scale=-1:{target_h}:flags=lanczos",
            ])
        elif len(paths) == 3:
            cmd.extend([
                "-filter_complex",
                f"[0:v][1:v]overlay=0:0:format=auto[b];[b][2:v]overlay=0:0:format=auto,scale=-1:{target_h}:flags=lanczos",
            ])
        else:
            return False

        cmd.extend(["-frames:v", "1", "-f", "rawvideo", "-pix_fmt", "rgba", tmp.name])
        res = subprocess.run(cmd, check=False, capture_output=True, text=True)
        if res.returncode != 0:
            print(f"[CHR WARN] ffmpeg failed for {dst.name}: {res.stderr.strip()}")
            return False

        raw = Path(tmp.name).read_bytes()
        raw_w = len(raw) // (4 * target_h)
        if raw_w <= 0:
            return False
        return _crop_and_pack_spr(raw, raw_w, target_h, dst)


BG_NAMES = ["club", "club_evening", "bedroom", "street", "corridor", "space"]

CHR_RECIPES = {
    "sayori_happy":    ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/a.png"],
    "sayori_shy":      ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/q.png"],
    "sayori_sad":      ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/u.png"],
    "sayori_creepy":   ["images/sayori/1l.png", "images/sayori/1r.png", "images/sayori/w.png"],
    "natsuki_happy":   ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/a.png"],
    "natsuki_shy":     ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/s.png"],
    "natsuki_shocked": ["images/natsuki/1l.png", "images/natsuki/1r.png", "images/natsuki/o.png"],
    "yuri_happy":      ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/a.png"],
    "yuri_shy":        ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/q.png"],
    "yuri_creepy":     ["images/yuri/1l.png", "images/yuri/1r.png", "images/yuri/y2.png"],
    "monika_happy":    ["images/monika/1l.png", "images/monika/1r.png", "images/monika/a.png"],
    "monika_shocked":  ["images/monika/1l.png", "images/monika/1r.png", "images/monika/p.png"],
    "monika_sad":      ["images/monika/1l.png", "images/monika/1r.png", "images/monika/g.png"],
    "monika_creepy":   ["images/monika/g1.png"],
}

REQUIRED_ASSETS = {
    "images/bg/club.png",
    "images/bg/club-skill.png",
    "images/bg/sayori_bedroom.png",
    "images/bg/bedroom.png",
    "images/bg/residential.png",
    "images/bg/corridor.png",
    "images/cg/monika/monika_room.png",
    "images/cg/monika/mask.png",
    *{layer for layers in CHR_RECIPES.values() for layer in layers},
}


def main() -> int:
    ap = argparse.ArgumentParser(description="Import PC DDLC / DDLC Plus assets into LittleFS data/")
    ap.add_argument("game_dir", type=Path, help="Path to DDLC game/ directory or install root")
    ap.add_argument("--out-data", type=Path, default=Path(__file__).resolve().parent.parent / "data")
    ap.add_argument("--sprite-height", type=int, default=220, help="Target sprite height before auto-crop")
    ap.add_argument("--rpy", type=Path, help="Optional Turkish .rpy file to extract SAY lines")
    args = ap.parse_args()

    game_dir = args.game_dir
    if (game_dir / "game").is_dir():
        game_dir = game_dir / "game"

    with tempfile.TemporaryDirectory() as tmp:
        work_root = Path(tmp)
        rpa = game_dir / "images.rpa"
        if rpa.exists():
            cnt = extract_rpa_selected(rpa, REQUIRED_ASSETS, work_root)
            print(f"[RPA] Selectively extracted {cnt} needed files from {rpa.name}")

        search_root = work_root if any(work_root.iterdir()) else game_dir

        bg_ok = 0
        for name in BG_NAMES:
            if build_background(search_root, name, args.out_data / "ddlc" / "bg" / f"{name}.jpg"):
                bg_ok += 1
            else:
                print(f"[BG WARN] Missing or failed: {name}")
        print(f"[BG] Converted {bg_ok}/{len(BG_NAMES)} backgrounds -> {args.out_data / 'ddlc' / 'bg'}")

        chr_ok = 0
        for name, layers in CHR_RECIPES.items():
            if build_sprite(search_root, layers, args.out_data / "ddlc" / "chr" / f"{name}.spr", args.sprite_height):
                chr_ok += 1
            else:
                print(f"[CHR WARN] Missing or failed: {name}")
        print(f"[CHR] Converted {chr_ok}/{len(CHR_RECIPES)} sprites -> {args.out_data / 'ddlc' / 'chr'}")

        if args.rpy and args.rpy.exists():
            lines_out = ["# Imported Turkish .rpy dialogue", "BG club", "MUSIC club"]
            pat = re.compile(r'^\s*(?:([a-zA-Z0-9_]+)\s+)?"(.+?)"\s*$')
            for raw_ln in args.rpy.read_text(encoding="utf-8", errors="ignore").splitlines():
                m = pat.match(raw_ln)
                if m:
                    spk = m.group(1) or "-"
                    txt = m.group(2).replace("|", "/")
                    lines_out.append(f"SAY {spk} | {txt}")
            out_vns = args.out_data / "story" / "ddlc_pc_tr.vns"
            out_vns.parent.mkdir(parents=True, exist_ok=True)
            out_vns.write_text("\n".join(lines_out) + "\n", encoding="utf-8")
            print(f"[RPY] Wrote {len(lines_out)} script lines -> {out_vns}")

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
