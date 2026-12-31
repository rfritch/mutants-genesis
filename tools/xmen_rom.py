"""Shared Konami X-Men (1992, 065-eba) arcade ROM loader and decoder."""
import os
import struct
import sys
import zipfile
from pathlib import Path
import numpy as np

# Your own copy of the arcade files: XMEN_ZIP, or xmen.zip in the project folder or in Downloads
ROOT = Path(__file__).resolve().parent.parent
DEFAULT_ZIP = next((p for p in (Path(os.environ.get("XMEN_ZIP", "?")), ROOT / "xmen.zip", Path.home() / "Downloads/xmen.zip") if p.is_file()),
                   ROOT / "xmen.zip")

# Konami K053247 16x16 block tile ordering (verified bit-exact against MAME)
XOFF = [0, 1, 4, 5, 16, 17, 20, 21]
YOFF = [0, 2, 8, 10, 32, 34, 40, 42]

# 8 arcade stages: (stage_num, name, boss_name, tile_pal_loads, enemy_pal_addr, boss_pal_addr)
# Tile palette load lists verified from 0x08336A..0x083435 in 68k ROM
STAGE_INFO = [
    (1, "CITY STREET",     "PYRO",        [(0x83F68, 0)],                 0x8416A, 0x841EC),
    (2, "SENTINEL FACTORY","THE BLOB",    [(0x8434E, 0)],                 0x84550, 0x845D2),
    (3, "ISLAND M JUNGLE", "WENDIGO",     [(0x8479A, 0)],                 0x848FC, 0x8497E),
    (4, "CRYSTAL CAVERN",  "NIMROD",      [(0x84B24, 0)],                 0x84CE6, 0x84D68),
    (5, "OCEAN RAFT",      "WHITE QUEEN", [(0x84ED0, 0), (0x85154, 16)],  0x850D2, 0x851B6),
    (6, "TEMPLE RUINS",    "JUGGERNAUT",  [(0x85318, 0)],                 0x8551A, 0x8559C),
    (7, "ASTEROID M",      "MYSTIQUE",    [(0x856FE, 0)],                 0x85860, 0x858E2),
    (8, "MAGNETO LAIR",    "MAGNETO",     [(0x85A44, 0)],                 0x85860, 0x85BA6),
]

HERO_NAMES = ["CYCLOPS", "COLOSSUS", "WOLVERINE", "STORM", "NIGHTCRAWLER", "DAZZLER"]


# Every file that is read: name, size, CRC-32. MAME keeps the two of the program (version EBA, set "xmene") apart from the others,
# which belong to the main set "xmen"
FILES = {
    "065-eba04.10d": (0x20000, 0x3588C5EC), "065-eba05.10f": (0x20000, 0x79CE32F8), "065-a02.9d": (0x40000, 0xB31DC44C),
    "065-a03.9f": (0x40000, 0x13842FE6), "065-a01.6f": (0x20000, 0x147D3A4D), "065-a06.1f": (0x200000, 0x5ADBCEE0),
    "065-a07.16l": (0x100000, 0xC5DC8FC4), "065-a08.15l": (0x100000, 0x6B649ACA), "065-a09.2h": (0x100000, 0xEA05D52F),
    "065-a10.2l": (0x100000, 0x96B91802), "065-a11.1l": (0x100000, 0x46DA948E), "065-a12.1h": (0x100000, 0x321ED07A),
}


def find_files(zip_path=DEFAULT_ZIP):
    """name -> (zip, member), whatever the files are called and in whatever folder of the zip they are. What the given zip lacks
    is looked for in xmene.zip and xmen.zip beside it. Ends with a list if anything is missing."""
    zip_path = Path(zip_path)
    if not zip_path.is_file():
        sys.exit(f"Your copy of the arcade files was not found: {zip_path} (see README)")
    zips = [zip_path] + [p for p in (zip_path.with_name("xmene.zip"), zip_path.with_name("xmen.zip")) if p.is_file() and not p.samefile(zip_path)]
    found, wrong, others = {}, {}, set()
    for p in zips:
        try:
            with zipfile.ZipFile(p) as z:
                members = z.infolist()
        except zipfile.BadZipFile:
            sys.exit(f"Not a zip file, or damaged: {p}")
        for m in members:
            base = m.filename.replace("\\", "/").split("/")[-1].lower()
            for name, (size, crc) in FILES.items():
                if (m.file_size, m.CRC) == (size, crc):
                    found.setdefault(name, (p, m.filename))
                elif base == name:
                    wrong[name] = f"{base} in {p.name} is another version or damaged (CRC {m.CRC:08x}, needed {crc:08x})"
            if base.endswith((".10d", ".10f")) and base not in FILES:
                others.add(base)
    missing = [n for n in FILES if n not in found]
    if missing:
        text = f"Arcade files are missing. Looked in: {', '.join(str(p) for p in zips)}\n"
        text += "".join(f"    {n:14} {wrong.get(n, 'not found')}\n" for n in missing)
        if any("eba" in n for n in missing):
            text += "The program files must be those of \"X-Men (4 Players ver EBA)\", which MAME calls xmene."
            text += f" This zip has another version's: {', '.join(sorted(others))}.\n" if others else "\n"
        if any("eba" not in n for n in missing):
            text += "MAME's xmene.zip holds only the two program files; the others are in xmen.zip.\n"
        sys.exit(text + "Put xmene.zip and xmen.zip in one folder and give either of them, or give one zip that holds all twelve files.")
    return found


class Files:
    def __init__(self, found): self.found, self.zips = found, {p: zipfile.ZipFile(p) for p, _ in found.values()}
    def __enter__(self): return self
    def __exit__(self, *_): [z.close() for z in self.zips.values()]
    def read(self, name): p, member = self.found[name]; return self.zips[p].read(member)


class XMenROM:
    def __init__(self, zip_path=DEFAULT_ZIP):
        self.zip_path = Path(zip_path)
        with Files(find_files(self.zip_path)) as z:
            # 1MB 68000 address space: 0x000000-0x03FFFF = eba04/eba05, 0x080000-0x0FFFFF = a02/a03
            e4, e5 = z.read("065-eba04.10d"), z.read("065-eba05.10f")
            a2, a3 = z.read("065-a02.9d"), z.read("065-a03.9f")
            rom = bytearray(0x100000)
            rom[0:0x40000:2] = e4
            rom[1:0x40000:2] = e5
            rom[0x80000:0x100000:2] = a2
            rom[0x80001:0x100000:2] = a3
            self.rom68k = bytes(rom)

            self.z80 = z.read("065-a01.6f")
            self.pcm = z.read("065-a06.1f")

            # K052109 8x8 4bpp planar tiles (65,536 tiles)
            a08 = np.frombuffer(z.read("065-a08.15l"), dtype=np.uint8).reshape(-1, 2)
            a07 = np.frombuffer(z.read("065-a07.16l"), dtype=np.uint8).reshape(-1, 2)
            tiles_raw = np.concatenate([a08, a07], axis=1).reshape(65536, 8, 4)
            bits = np.unpackbits(tiles_raw, axis=2).reshape(65536, 8, 4, 8)
            self.tiles_px = (
                bits[:, :, 0, :]
                | (bits[:, :, 1, :] << 1)
                | (bits[:, :, 2, :] << 2)
                | (bits[:, :, 3, :] << 3)
            ).astype(np.uint8)

            # K053247 16x16 4bpp packed sprites (32,768 tiles)
            a09 = np.frombuffer(z.read("065-a09.2h"), dtype=np.uint8).reshape(-1, 2)[:, ::-1]
            a10 = np.frombuffer(z.read("065-a10.2l"), dtype=np.uint8).reshape(-1, 2)[:, ::-1]
            a12 = np.frombuffer(z.read("065-a12.1h"), dtype=np.uint8).reshape(-1, 2)[:, ::-1]
            a11 = np.frombuffer(z.read("065-a11.1l"), dtype=np.uint8).reshape(-1, 2)[:, ::-1]
            spr_raw = np.concatenate([a09, a10, a12, a11], axis=1).reshape(32768, 16, 8)
            spr_px = np.empty((32768, 16, 16), dtype=np.uint8)
            spr_px[:, :, 0::2] = (spr_raw >> 4) & 0xF
            spr_px[:, :, 1::2] = spr_raw & 0xF
            self.spr_px = spr_px

    def u16(self, addr):
        return struct.unpack_from(">H", self.rom68k, addr)[0]

    def u32(self, addr):
        return struct.unpack_from(">I", self.rom68k, addr)[0]

    def decode_pal15(self, addr):
        """Decode a 16-color xBGR1555 palette from 68k ROM to (16, 3) uint8 RGB."""
        words = struct.unpack_from(">16H", self.rom68k, addr)
        cols = np.zeros((16, 3), dtype=np.uint8)
        for i, w in enumerate(words):
            cols[i, 0] = ((w >> 0) & 31) * 255 // 31
            cols[i, 1] = ((w >> 5) & 31) * 255 // 31
            cols[i, 2] = ((w >> 10) & 31) * 255 // 31
        cols[0] = (0, 0, 0)
        return cols

    def load_pal_block(self, src, start_pal, palram):
        """Load sequential xBGR1555 colors until 0xFFFF sentinel into palram (2048, 3)."""
        p = src
        idx = start_pal * 16
        while p < len(self.rom68k) - 1:
            w = struct.unpack_from(">H", self.rom68k, p)[0]
            p += 2
            if w == 0xFFFF:
                break
            if idx < len(palram):
                palram[idx, 0] = ((w >> 0) & 31) * 255 // 31
                palram[idx, 1] = ((w >> 5) & 31) * 255 // 31
                palram[idx, 2] = ((w >> 10) & 31) * 255 // 31
            idx += 1

    def get_hero_palette(self, hero_idx):
        return self.decode_pal15(0x26430 + hero_idx * 0x22)

    def get_anim_frames(self, entity_id, group_id, anim_id, max_frames=24):
        """Return list of (duration, piece_ptr, piece_count) for an animation script.

        A script word with bit 7 set is a command followed by an address: 0x80 = end, 0x81 = loop to address,
        0x82 = go back to standing; every other command raises an event (sound, shot) and goes on at the address.
        """
        ep = self.u32(0x26A20 + entity_id * 4)
        gp = self.u32(ep + group_id * 4)
        ap = self.u32(gp + anim_id * 4)
        if not (0x1000 <= ap < 0x100000):
            return []
        frames = []
        fp = ap
        seen = set()
        while len(frames) < max_frames and fp + 6 <= len(self.rom68k) and fp not in seen:
            seen.add(fp)
            dur, b1 = self.rom68k[fp], self.rom68k[fp + 1]
            arg = self.u32(fp + 2)
            if b1 & 0x80:
                if b1 <= 0x82 or not (0x1000 <= arg < 0x100000):
                    break
                fp = arg
                continue
            pptr = arg & 0x00FFFFFE
            if 0x1000 <= pptr < 0x100000:
                frames.append((max(1, dur), pptr, (b1 & 0x7F) + 1))
            fp += 10 if (arg & 1) else 6
        return frames

    def render_metasprite_indexed(self, pptr, cnt, strip_shadow=True, skip_alt_pal=False, cw=144, ch=144):
        """Render a K053247 metasprite into an indexed (ch, cw) array. Anchor is (cw//2, ch-16)."""
        buf = np.zeros((ch, cw), dtype=np.uint8)
        cx, cy = cw // 2, ch - 16
        for p in range(cnt - 1, -1, -1):
            off = pptr + p * 6
            if off + 6 > len(self.rom68k):
                continue
            dx, dy_raw, attr, code_raw = struct.unpack_from(">hBBH", self.rom68k, off)
            if skip_alt_pal and (code_raw & 0x8000):
                continue
            dy = dy_raw - 256 if dy_raw >= 0xC0 else dy_raw
            w_t = 1 << (attr & 3)
            h_t = 1 << ((attr >> 2) & 3)
            fx = (attr >> 4) & 1
            fy = (attr >> 5) & 1
            code = code_raw & 0x7FFF
            blk = np.zeros((h_t * 16, w_t * 16), dtype=np.uint8)
            for ty in range(h_t):
                for tx in range(w_t):
                    blk[ty * 16 : (ty + 1) * 16, tx * 16 : (tx + 1) * 16] = self.spr_px[
                        (code + XOFF[tx] + YOFF[ty]) & 0x7FFF
                    ]
            if fx:
                blk = blk[:, ::-1]
            if fy:
                blk = blk[::-1, :]
            if strip_shadow:
                blk = np.where(blk == 15, 0, blk)
            x0 = cx + dx - w_t * 8
            y0 = cy - dy - h_t * 8
            sy0 = max(0, -y0)
            sy1 = min(blk.shape[0], ch - y0)
            sx0 = max(0, -x0)
            sx1 = min(blk.shape[1], cw - x0)
            if sy1 > sy0 and sx1 > sx0:
                sub = blk[sy0:sy1, sx0:sx1]
                dst = buf[y0 + sy0 : y0 + sy1, x0 + sx0 : x0 + sx1]
                m = sub != 0
                dst[m] = sub[m]
        return buf, cx, cy

    def render_sprite_block(self, code, w_tiles=4, h_tiles=4):
        """Render a raw K053247 multi-tile block (e.g. 64x64 character portrait)."""
        blk = np.zeros((h_tiles * 16, w_tiles * 16), dtype=np.uint8)
        for ty in range(h_tiles):
            for tx in range(w_tiles):
                blk[ty * 16 : (ty + 1) * 16, tx * 16 : (tx + 1) * 16] = self.spr_px[
                    (code + XOFF[tx] + YOFF[ty]) & 0x7FFF
                ]
        return blk

    def get_stage_desc(self, stage_idx):
        off = 0xD490 + stage_idx * 36
        return struct.unpack_from(">IIIIIIIIHH", self.rom68k, off)


def rgb888_to_md(rgb):
    """Convert (N, 3) uint8 RGB to Genesis CRAM words: 0000_BBB0_GGG0_RRR0."""
    r = (np.clip(rgb[:, 0].astype(np.int32), 0, 255) * 7 + 127) // 255
    g = (np.clip(rgb[:, 1].astype(np.int32), 0, 255) * 7 + 127) // 255
    b = (np.clip(rgb[:, 2].astype(np.int32), 0, 255) * 7 + 127) // 255
    return ((b << 9) | (g << 5) | (r << 1)).astype(np.uint16)


def md_to_rgb888(words):
    """Convert Genesis CRAM words back to (N, 3) uint8 RGB for exact color matching."""
    r = ((words >> 1) & 7) * 255 // 7
    g = ((words >> 5) & 7) * 255 // 7
    b = ((words >> 9) & 7) * 255 // 7
    return np.stack([r, g, b], axis=-1).astype(np.uint8)


def quantize_rgb_to_md_palette(rgb_pixels, mask, n_colors=15, forced_colors=None):
    """Build an optimal Genesis RGB333 palette (16 entries, index 0 = transparent black).
    Uses perceptual weighted RGB k-means / median-cut via PIL then snaps to MD RGB333.
    Returns (pal_md[16] uint16, pal_rgb[16,3] uint8).
    """
    from PIL import Image

    forced = list(forced_colors or [])
    k = max(1, n_colors - len(forced))
    pts = rgb_pixels[mask]
    if len(pts) == 0:
        pal_rgb = np.zeros((16, 3), dtype=np.uint8)
        for i, c in enumerate(forced[:15]):
            pal_rgb[i + 1] = c
        pal_md = rgb888_to_md(pal_rgb)
        return pal_md, md_to_rgb888(pal_md)

    # Subsample up to 40,000 pixels for fast, deterministic PIL median-cut quantization
    if len(pts) > 40000:
        step = len(pts) // 40000
        pts = pts[::step]
    w = int(np.ceil(np.sqrt(len(pts))))
    pad = np.zeros((w * w, 3), dtype=np.uint8)
    pad[: len(pts)] = pts
    im = Image.fromarray(pad.reshape(w, w, 3), mode="RGB")
    q = im.quantize(colors=k, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    raw_pal = np.array(q.getpalette()[: k * 3], dtype=np.uint8).reshape(-1, 3)

    pal_rgb = np.zeros((16, 3), dtype=np.uint8)
    idx = 1
    for c in forced:
        if idx < 16:
            pal_rgb[idx] = c
            idx += 1
    # Deduplicate after snapping to Genesis 3-bit RGB333
    seen = set()
    for i in range(1, idx):
        seen.add(int(rgb888_to_md(pal_rgb[i : i + 1])[0]))
    for c in raw_pal:
        wmd = int(rgb888_to_md(c.reshape(1, 3))[0])
        if wmd not in seen and idx < 16:
            seen.add(wmd)
            pal_rgb[idx] = c
            idx += 1
    pal_md = rgb888_to_md(pal_rgb)
    pal_md[0] = 0
    return pal_md, md_to_rgb888(pal_md)


def remap_rgb_to_palette(rgb, mask, pal_rgb, start_idx=1, end_idx=15):
    """Map RGB image to palette indices [start_idx..end_idx], setting ~mask to 0."""
    # Perceptual weights: R=2, G=4, B=1
    sub_pal = pal_rgb[start_idx : end_idx + 1].astype(np.int32)
    h, w, _ = rgb.shape
    out = np.zeros((h, w), dtype=np.uint8)
    pts = rgb[mask].astype(np.int32)
    if len(pts) == 0:
        return out
    # Vectorized chunked nearest-color search
    res = np.empty(len(pts), dtype=np.uint8)
    chunk = 16384
    for i in range(0, len(pts), chunk):
        p = pts[i : i + chunk, None, :]  # (C, 1, 3)
        diff = p - sub_pal[None, :, :]  # (C, K, 3)
        dist = 2 * diff[:, :, 0] ** 2 + 4 * diff[:, :, 1] ** 2 + diff[:, :, 2] ** 2
        res[i : i + chunk] = np.argmin(dist, axis=1) + start_idx
    out[mask] = res
    return out


def pack_tile_4bpp(tile_8x8):
    """Pack an 8x8 uint8 (0..15) tile into 32 bytes of Sega Genesis VDP 4bpp format."""
    t = tile_8x8 & 0x0F
    packed = (t[:, 0::2] << 4) | t[:, 1::2]
    return packed.astype(np.uint8).tobytes()
