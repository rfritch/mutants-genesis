# Mutants for the Genesis

An engine for the Sega Genesis / Mega Drive, with the tools that turn **your own copy** of the arcade files of Konami's *X-Men* (1992)
into a playable beat 'em up. No add-on and no extra processor, but the game is 6.5 MB: more than a Genesis can address at once, so the
cartridge (or flash cartridge, or emulator) must be able to switch 512 KB pages the way Sega's own 5 MB *Super Street Fighter II* did.

**No game files are included.** This repository holds only the engine and the tools. Graphics, stages, sound and music come from your own
`xmen.zip` when you build. Please do not post built games here.

This is an unofficial, non-commercial fan project. It is not made, approved or supported by Konami, Marvel or Sega. *X-Men* and its
characters, *Genesis* and *Sega* belong to their owners and are named here only to say what the software reads and runs on.

## What is in it

Six heroes with their mutant powers, all eight stages at full length, eight bosses in the arcade's order, one or two players (the second may join at any time),
continues, and the arcade's own songs.

The arcade's story scenes, with their speech, music and effects: the intro with Magneto, the logo, the opening before stage 1, what happens
after each boss, and the ending with its credits. They run at the arcade's pace, picture for picture. The hero select is laid out like the arcade's.

Read from the arcade's program rather than made up: the colour every character wears, who comes when and how many, how soldiers
and bosses move, choose and time their attacks, how the bosses make their entrances, how fast the heroes walk and jump, which blows make up
their combos with the reach and timing of each, what every blow takes and when somebody goes down, what a mutant power costs, and what can be
picked up. With one player nothing can: the arcade only sends the few soldiers
who carry health or a power when two or more play.

What the arcade has and this doesn't:

- Two players instead of up to six, at most five enemies at a time, four kinds of soldier.
- No demonstration play and no table of scores while nobody plays: the story starts again instead. Songs stop at once where the arcade fades them out.
- About 60 colours at once, in the story scenes too. A boss has 13 to himself, the two kinds of soldier in a stage share 13, and so does player 2 with them.
- Gun turrets, wasps, plants, slime, bats, fish and the two bosses halfway through stages 3 and 4. Where the arcade sends a third kind of
  soldier, one of the stage's two takes his place.
- Enemies follow the arcade's rules, not its every step. In a one-minute duel (`tools/arcade.py`) most kinds knock a hero down about as
  often as in the arcade. Nimrod strikes more often here, and Magneto stays closer.
- Some attacks are simplified: flames, Monolith's magic and what the big Sentinel leaves behind are drawn with the common explosion.
- Wendigo and Monolith leap in from the edge of the screen; how the arcade ends their entrances was never seen, so that part is a guess.
- The reach of one or two of Cyclops's blows is estimated, and Dazzler cannot throw anybody. The score was written for this version.
- About a fifth of the drum hits and a quarter of the sampled instrument notes are left out; samples play at 11 kHz.

## Build

You need:

- `xmen.zip`, the set with the files `065-eba04.10d` and `065-eba05.10f`. Only this one has been tried
- Python 3 with `numpy` and `Pillow`
- `m68k-elf-gcc` on the PATH, or its folder in the environment variable `GCC_BIN`
- a C compiler for your own computer (`gcc` or `clang`): it builds the small program that runs the arcade's sound code

```
python build.py path/to/xmen.zip
```

The first build also plays the arcade's program through every stage to record its story scenes, which takes about a minute.
The game is written to `output/mutants.md`. It has been built on Windows only.

## Play

Tested in PicoDrive; a short look in BlastEm, which shows the intro and title correctly. **Never tried on a real console**, and the sound mix has only been measured, not judged by ear.

| Button | Action |
|---|---|
| D-pad | Walk |
| B | Attack: three blows in a row, as long as each one lands. Which ones depends on the distance |
| Up or down + direction + B | Other blows to begin with |
| B, close to a Sentinel | Sometimes a throw |
| B, somebody behind you | Sometimes a kick backwards |
| B, standing at somebody on the ground | Tread on him |
| C, then B | Flying kick |
| C | Jump |
| A | Mutant power: costs one of the blue balls, or 3 of the 10 points of health when none is left. On the title: pick the first stage |
| Start | Start, pause, join as second player, skip a story scene |

One player: full speed nearly always. Two players: 2 to 3 frames in 100 are lost.

## How it works

- **Stages:** the camera only moves right, so every background tile needs a place in video memory only for the stretch where it can be seen.
  The converter works out in advance when each tile comes and goes. That way a stage can use over 2,000 different tiles although
  fewer than 1,000 fit at a time.
- **Sprites:** animations follow the arcade's own scripts. Pictures are copied to video memory when they are needed.
- **Enemies:** `convert_waves.py` reads the arcade's lists of who appears where, for one and for two players, and fits the distances to the
  length of the stages here.
- **Fighting:** the arcade counts twice. A blow first wears down a guard; only when that is gone its owner falls, and only then the health
  bar gets shorter. `enemies.c` has a table of all attacks with their moment of contact, length, reach and damage, measured with
  `arcade68k.c`, a small 68000 interpreter that runs the arcade's own program. `combat.c` has the same for the heroes. A blow reaches eight
  steps up or down the street, so one has to line up with an enemy.
- **Colours:** the two kinds of soldier of a stage share one palette. A boss fights alone, so the palette is swapped for his own. Where two
  stages have the same soldiers in different colours, the pictures are stored once and arranged so that both sets of colours fit. The status bar has colours of its own, switched
  while the picture is being drawn.
- **Story scenes:** `record_scenes.py` runs the arcade's program and writes down what its video chips were told in every picture.
  `convert_scenes.py` rebuilds those pictures from Genesis tiles, sprites and colours, works out what has to reach video memory by when, and
  `scenelz.c` packs the result. Only the scenes and their sounds lie in the pages beyond the first 4 MB. The heroes in them are the ones being played.
- **Music:** `soundlog.c` runs the arcade's sound program and records what it tells its two sound chips. The synthesizer part goes to five
  FM voices. Drums and sampled instruments are played by the Z80, which mixes four streams at 11 kHz.
- **Effects:** which blow, shot or power makes which sound was read from the arcade's program. Lasers and powers come from its FM chip, so
  `ym2151.c` plays them into samples while building.

| | |
|---|---|
| `md/` | Genesis program: `main.c` loop and menus, `combat.c` players, `enemies.c`, `render.c` picture, `audio.c` songs and effects, `start.s` |
| `tools/xmen_rom.py` | reads the arcade files |
| `tools/convert_*.py` | stages, sprites, story scenes, sound |
| `tools/z80driver.py` | the Z80's program and its small assembler |

## Tests

Set `PICODRIVE` to your `picodrive_libretro` file. No window is opened.

```
python tools/check.py 0 2                     # a bot plays stage 1 with hero 2: time, lost frames (it refills its health)
python tools/playthrough.py --search 1        # the whole game with every hero, controller only, no help
python tools/playthrough.py --record run.mp4  # the same, as a video (needs ffmpeg)
python tools/arcade.py                        # the same duels in the arcade's program and here, side by side
```

## Licence

The code is under the MIT licence (`LICENSE`). It does not cover anything the tools take from your arcade files. Credits: `THIRD_PARTY.md`.
