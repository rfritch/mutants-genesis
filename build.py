"""Build the game from your own arcade files -> output/mutants.md.

Usage:
  python build.py [xmen.zip] # Incremental build (reuses converted assets if present)
  python build.py --assets   # Full rebuild of all graphics, stages, sprites & audio from xmen.zip
"""
import json
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent
sys.path.insert(0, str(ROOT / "tools"))
import preflight

BUILD = ROOT / "build"
OUT = ROOT / "output" / "mutants.md"


def tool(name):
    t = shutil.which("m68k-elf-" + name, path=os.environ.get("GCC_BIN", "") + os.pathsep + os.environ.get("PATH", ""))
    return t or sys.exit(f"Cannot find m68k-elf-{name}. Put it on the PATH or its folder in GCC_BIN.")


ROM_SIZE = 0x400000  # what the 68000 sees at once; the story scenes come after it, in pages of 512 KB
DATA_BASE = 0x020000  # Reserve 128 KB (0x000200..0x01FFFF) for 68k code + rodata


def run(*cmd):
    """One step; what it says appears at once and is kept in build/log.txt"""
    what = " ".join(Path(str(c)).name if i < 2 else str(c) for i, c in enumerate(cmd[:4]))
    if str(cmd[0]) == sys.executable:
        print(f"--- {what}", flush=True)
        cmd = (cmd[0], "-u", *cmd[1:])
    p = subprocess.Popen([str(c) for c in cmd], cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True,
                         encoding="utf-8", errors="replace", env=dict(os.environ, PYTHONIOENCODING="utf-8"))
    with open(BUILD / "log.txt", "a", encoding="utf-8") as log:
        log.write(f"--- {what}\n")
        for line in p.stdout:
            print(line.encode(sys.stdout.encoding or "ascii", "replace").decode(sys.stdout.encoding or "ascii"), end="", flush=True)
            log.write(line)
        code = p.wait()
        if code:
            log.write(f"failed ({code})\n")
            sys.exit(f"This step of the build failed ({code}): {what}\nWhat it said is above and in {BUILD / 'log.txt'}")


def main():
    BUILD.mkdir(parents=True, exist_ok=True)
    OUT.parent.mkdir(parents=True, exist_ok=True)

    rebuild_assets = "--assets" in sys.argv
    files = [a for a in sys.argv[1:] if not a.startswith("--")]
    if files:
        if not Path(files[0]).is_file():
            sys.exit(f"Not found: {files[0]}")
        os.environ["XMEN_ZIP"] = str(Path(files[0]).resolve())
    cc = tool("gcc")
    oc = tool("objcopy")
    preflight.check((cc, oc))
    (BUILD / "log.txt").write_text("")
    import numpy as np
    import z80driver
    if rebuild_assets or not (BUILD / "stages_meta.json").exists():
        run(sys.executable, "tools/convert_stages.py")
    if rebuild_assets or not (BUILD / "sprites_meta.json").exists():
        run(sys.executable, "tools/convert_sprites.py")
    if rebuild_assets or not (BUILD / "waves.json").exists():
        run(sys.executable, "tools/convert_waves.py")
    if rebuild_assets or not (BUILD / "floor.bin").exists():
        run(sys.executable, "tools/convert_floor.py")
    if rebuild_assets or not (BUILD / "audio_meta.json").exists():
        run(sys.executable, "tools/convert_audio.py")
    if not (BUILD / "scenes/c7.npz").exists():
        run(sys.executable, "tools/record_scenes.py")
    if rebuild_assets or not (BUILD / "scenes_meta.json").exists():
        run(sys.executable, "tools/convert_scenes.py")

    stages_meta = json.loads((BUILD / "stages_meta.json").read_text())
    sprites_meta = json.loads((BUILD / "sprites_meta.json").read_text())
    audio_meta = json.loads((BUILD / "audio_meta.json").read_text())

    scenes_meta = json.loads((BUILD / "scenes_meta.json").read_text())

    (BUILD / "z80_pcm.bin").write_bytes(z80driver.build())      # always: it has to go with md/audio.c

    # Pack all binary assets into the ROM starting at DATA_BASE
    rom = bytearray(b"\xFF" * ROM_SIZE)
    cursor = DATA_BASE
    defs = []

    def put_asset(name, data, align=32):
        nonlocal cursor
        cursor = (cursor + align - 1) & ~(align - 1)
        assert cursor + len(data) <= ROM_SIZE, f"ROM overflow at {name}: {cursor + len(data):#x} > {ROM_SIZE:#x}"
        rom[cursor : cursor + len(data)] = data
        addr = cursor
        cursor += len(data)
        defs.append(f"#define {name}_ADDR 0x{addr:06X}UL")
        defs.append(f"#define {name}_LEN  {len(data)}UL")
        return addr

    put_asset("Z80_DRIVER", (BUILD / "z80_pcm.bin").read_bytes(), 16)
    put_asset("PCM_BANK", (BUILD / "pcm_bank.bin").read_bytes(), 32768)
    put_asset("SND_TABLE", (BUILD / "snd_table.bin").read_bytes(), 16)
    put_asset("BGM_BANK", (BUILD / "bgm_bank.bin").read_bytes(), 16)
    put_asset("HUD_TILES", (BUILD / "hud_tiles.bin").read_bytes(), 32)
    put_asset("PORTRAITS64", (BUILD / "portraits_64.bin").read_bytes(), 32)
    put_asset("PORTRAITS32", (BUILD / "portraits_32.bin").read_bytes(), 32)
    put_asset("SPR_FRAMES", (BUILD / "spr_frames.bin").read_bytes(), 16)
    put_asset("SPR_PIECES", (BUILD / "spr_pieces.bin").read_bytes(), 16)
    put_asset("STATIC_FX", (BUILD / "static_fx.bin").read_bytes(), 32)
    put_asset("LETTERS", (BUILD / "letters.bin").read_bytes(), 32)
    put_asset("CAST_PENS", (BUILD / "cast_pens.bin").read_bytes(), 16)
    put_asset("COMMON_FX", (BUILD / "common_fx.bin").read_bytes(), 32)
    put_asset("SPR_TILES", (BUILD / "spr_tiles.bin").read_bytes(), 32)

    stage_addrs = []
    for i in range(8):
        addr = put_asset(f"STAGE_{i+1}", (BUILD / f"stage_{i+1}.bin").read_bytes(), 32)
        stage_addrs.append(addr)
    put_asset("STAGE_FLOOR", (BUILD / "floor.bin").read_bytes(), 16)

    # While a scene plays, other pages are switched in at 0x300000: whatever it needs must lie below
    heroes = 1 + max(sf + nf - 1 for h in sprites_meta["hero_anim_map"] for sf, nf, _ in h)
    spr = next(int(d.split()[2][:-2], 16) for d in defs if d.startswith("#define SPR_TILES_ADDR"))
    top = max(struct.unpack_from(">IHB", (BUILD / "spr_frames.bin").read_bytes(), 10 * i)[0] for i in range(heroes))
    assert spr + top + 78 * 32 <= 0x300000 and all(int(d.split()[2][:-2], 16) < 0x300000 for d in defs if "_ADDR" in d and "STAGE" not in d and "SPR_TILES" not in d)
    for name in ("scene_pcm0", "scene_pcm1", *(f"scene_page{i}" for i in range(scenes_meta["pages"]))):
        page = (BUILD / f"{name}.bin").read_bytes()
        assert len(page) <= 0x80000, name
        rom += page + b"\xFF" * (0x80000 - len(page))

    # Generate build/layout.h
    lines = [
        "#ifndef LAYOUT_H",
        "#define LAYOUT_H",
        "#include <stdint.h>",
        '#include "engine.h"',
        "",
    ]
    lines.extend(defs)
    lines.append(f"#define TOTAL_SPR_FRAMES {sprites_meta['total_frames']}")
    lines.append(f"#define BGM_COUNT {len(audio_meta['bgm'])}")
    lines.append("")

    # Stage addresses
    lines.append(
        "static const uint32_t STAGE_ADDRS[8] = { "
        + ", ".join(f"0x{a:06X}UL" for a in stage_addrs)
        + " };"
    )

    # Story scenes
    lines.append("enum { " + ", ".join(f"SCENE_{s['name']}" for s in scenes_meta["scenes"]) + " };")
    lines.append(f"static const SceneDef SCENES[{len(scenes_meta['scenes'])}] = {{ "
                 + ", ".join(f"{{{s['mode']}, {s['pcm']}, {10 + s['page']}, 0, 0x{s['offset']:X}UL}}" for s in scenes_meta["scenes"]) + " };")
    for k, v in scenes_meta["letters"].items():
        lines.append(f"#define LETTERS_{k.upper()} " + json.dumps(v))

    # Effects, and what the numbers in the songs stand for
    sfx = [str(s["blocks"]) for s in audio_meta["sfx"]]
    for k, v in audio_meta["moves"].items():     # which sound each hero's blows and jump kick make: the swing, and when it lands
        lines.append(f"static const uint8_t HERO_{k.upper()}_SFX[6][{len(v[0])}] = {{ " + ", ".join("{ " + ", ".join(map(str, r)) + " }" for r in v) + " };")
    lines.append(f"static const uint16_t SFX_BLOCKS[{len(sfx)}] = {{ " + ", ".join(sfx) + " };")
    lines.append(f"#define SND_SILENT {audio_meta['silent']}")
    lines.append(f"static const uint8_t YM_CODES[{len(audio_meta['codes'])}][2] = {{ "
                 + ", ".join(f"{{{p * 2},{r}}}" for p, r in audio_meta["codes"]) + " };")

    # BGM offsets
    bgm_offs = [str(b["offset"]) + "UL" for b in audio_meta["bgm"]]
    lines.append(
        f"static const uint32_t BGM_OFFSETS[{len(bgm_offs)}] = {{ " + ", ".join(bgm_offs) + " };"
    )
    lines.append("")

    # Hero palettes (6 x 16 Genesis CRAM words)
    lines.append("static const uint16_t HERO_PALS_MD[6][16] = {")
    for p in sprites_meta["hero_pals_md"]:
        lines.append("    { " + ", ".join(f"0x{c:04X}" for c in p) + " },")
    lines.append("};")

    # The enemies' palette line, one per cast (a stage's soldiers, or a boss)
    casts = len(sprites_meta["cast_pal3_md"])
    lines.append(f"static const uint16_t CAST_PAL3_MD[{casts}][16] = {{")
    for p in sprites_meta["cast_pal3_md"]:
        lines.append("    { " + ", ".join(f"0x{c:04X}" for c in p) + " },")
    lines.append("};")

    # Animation tables
    lines.append("static const AnimDef HERO_ANIM_TABLE[6][HANIM_COUNT] = {")
    for h in sprites_meta["hero_anim_map"]:
        row = ", ".join(f"{{{sf}, {nf}, {d}}}" for sf, nf, d in h)
        lines.append(f"    {{ {row} }},")
    lines.append("};")

    def table(name, dims, rows):
        def brace(v):
            return "{" + ", ".join(brace(x) if isinstance(x, list) else str(x) for x in v) + "}"
        lines.append(f"static const {name}{dims} = {brace(rows)};")

    table("AnimDef ENEMY_ANIM_TABLE", f"[{casts}][2][EANIM_COUNT]", sprites_meta["enemy_anim_map"])
    table("AnimDef FX_ANIM_TABLE", f"[{casts}][FX_COUNT]", sprites_meta["fx_anim_map"])
    table("uint8_t CAST_TYPES", f"[{casts}][2]", sprites_meta["cast_types"])
    table("uint8_t CAST_GROUP", f"[{casts}]", sprites_meta["cast_group"])
    table("uint8_t STAGE_CAST", "[8]", sprites_meta["stage_cast"])
    table("uint8_t HERO_DIST", "[6][32]", sprites_meta["hero_dist"])
    table("uint8_t HERO_SERIES", "[6][24][3]", sprites_meta["hero_series"])
    table("uint8_t HERO_SLANT", "[6][2][3]", sprites_meta["hero_slant"])
    lines.append(f"#define FIRE_FROM {sprites_meta['fire_from']}")
    waves = json.loads((BUILD / "waves.json").read_text())
    table("Spawn SPAWNS", f"[{sum(map(len, waves))}]", [e for w in waves for e in w])
    table("uint16_t SPAWN_FIRST", "[9]", [sum(map(len, waves[:i])) for i in range(9)])
    lines.append("")
    lines.append("#endif")
    (BUILD / "layout.h").write_text("\n".join(lines) + "\n")

    # Write linker script
    (BUILD / "md.ld").write_text(
        f"""SECTIONS {{
  .boot 0x000000 : {{ *(.text.boot) . = ALIGN(4); }}
  .text : {{ *(.text .text.*) *(.rodata .rodata.*) . = ALIGN(4); }}
  __data_rom = LOADADDR(.data);
  .data 0xFF0000 : AT(ADDR(.text) + SIZEOF(.text)) {{
    __data_start = .;
    *(.data .data.*)
    . = ALIGN(2);
  }}
  __data_words = SIZEOF(.data) / 2;
  .bss : {{ *(.bss .bss.*) *(COMMON) . = ALIGN(4); }}
}}
"""
    )

    cflags = [
        "-m68000", "-O3", "-mshort", "-fomit-frame-pointer",
        "-ffreestanding", "-std=gnu99", "-Wall", "-Wextra",
        "-Wno-unused-function", "-Ibuild", "-Imd",
    ]

    run(cc, "-m68000", "-c", "md/start.s", "-o", "build/start.o")
    objs = ["build/start.o"]
    for src in ("md/main.c", "md/audio.c", "md/render.c", "md/combat.c", "md/enemies.c"):
        obj = "build/" + Path(src).stem + ".o"
        run(cc, *cflags, "-c", src, "-o", obj)
        objs.append(obj)

    run(
        cc, "-m68000", "-mshort", "-T", "build/md.ld", "-nostdlib",
        "-Wl,-Map,build/md.map", *objs, "-o", "build/md.elf", "-lgcc",
    )
    run(oc, "-O", "binary", "-j", ".boot", "-j", ".text", "-j", ".data", "build/md.elf", "build/code.bin")

    code = (BUILD / "code.bin").read_bytes()
    assert len(code) <= DATA_BASE, f"68k code ({len(code):#x}) exceeds DATA_BASE ({DATA_BASE:#x})"
    rom[: len(code)] = code

    struct.pack_into(">I", rom, 0x1A4, len(rom) - 1)

    # Compute & patch official Sega Genesis 16-bit ROM checksum at 0x018E
    words = np.frombuffer(bytes(rom[0x200:]), dtype=">u2")
    checksum = int(words.astype(np.uint64).sum()) & 0xFFFF
    struct.pack_into(">H", rom, 0x18E, checksum)

    OUT.write_bytes(rom)
    print(
        f"\nSUCCESS: {OUT} ({len(rom) // 1024} KB ROM, checksum=0x{checksum:04X})\n"
        f"  68k code: {len(code) // 1024} KB | Assets used: {(cursor - DATA_BASE) // 1024} KB | "
        f"Free ROM: {(ROM_SIZE - cursor) // 1024} KB"
    )


if __name__ == "__main__":
    preflight.guarded(main)
