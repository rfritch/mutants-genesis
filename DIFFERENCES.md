# What still differs from the arcade

The aim is a game that matches the arcade one to one. This is everything known to be different, as of 31 December 2026.
The numbers come from the build tools and from `tools/arcade.py`, which runs the arcade's own program next to this one.

How to read the marks:

- **Console limit**: the Genesis cannot do it, or not at a playable speed.
- **To do**: it could be done, and hasn't been.
- **Unsure**: what the arcade does here was not found out, so this version contains a guess or an estimate.

## Crowd and cast

| | Arcade | Here | Mark |
|---|---|---|---|
| Players | up to six | two | Console limit |
| Enemies at a time | more | five at most | Console limit |
| Kinds of soldier in one stage | up to three or more | two; one of them stands in for the third | Console limit (colours) |
| Bosses halfway through stages 3 and 4 | there | missing | To do |
| Gun turrets, wasps, plants, slime, bats, fish | there | missing | To do |
| Bomb that hurries players who stand about | there | missing | To do |

## Picture

| | Arcade | Here | Mark |
|---|---|---|---|
| Colours | hundreds at once | about 60. A boss has 13, a stage's two kinds of soldier share 13 | Console limit |
| Player 2 | own colours | shares the enemies' colours, so his costume is a near match | Console limit |
| Stage tiles | all | all but 78 in stage 3, which were swapped for similar ones | Console limit |
| Sentinels who carry health or a power (two players only) | wear their own pink or white | look like the others | To do |
| Flames, Monolith's magic, what the big Sentinel leaves behind | drawn for each | the common explosion | To do |
| Two animation pictures, one of Colossus's power and one of the heavy Sentinel falling | there | left out: too large to load in time | Console limit |
| Status bar | two to six players | redrawn for two players | Console limit |
| Shape of the picture | 288 pixels fill the width of the screen | the same 288 with a black border: the Genesis shows 256 or 320 across. On a television everything is about a tenth narrower | Console limit |
| Hero's name over him at the start of a stage | there | missing | To do |

## Fighting

One enemy against a hero who only stands there, for a minute. "Knocked down" is how often he fell. Bosses skip their entrances here, so the time of
their first blow can't be compared.

| Enemy | Knocked down: arcade | here | Share of time striking: arcade | here |
|---|---|---|---|---|
| Sentinel | 19 | 18 | 33% | 31% |
| Heavy Sentinel | 20 | 23 | 16% | 17% |
| Alligator man | 26 | 23 | 39% | 32% |
| Hovering soldier | 5 | 5 | 15% | 18% |
| Pyro | 19 | 21 | 50% | 73% |
| Blob | 25 | 24 | 15% | 15% |
| Wendigo | 24 | 20 | 39% | 31% |
| Nimrod | 17 | 24 | 15% | 29% |
| White Queen | 22 | 22 | 22% | 27% |
| Juggernaut | 29 | 24 | 23% | 16% |
| Living Monolith | 24 | 21 | 48% | 31% |
| Magneto | 19 | 18 | 17% | 22% |

| | Arcade | Here | Mark |
|---|---|---|---|
| Nimrod | keeps his distance | comes closer, strikes twice as much | To do |
| Magneto | keeps his distance | stays about half as far away | To do |
| Pyro | strikes half the time | nearly three quarters of the time | To do |
| Hovering soldier | mostly hangs in the air | moves about most of the time | To do |
| Wendigo's and Monolith's entrance | ends in a way never seen in the tests | they leap in from the edge of the screen | Unsure |
| Low rocks | one can jump onto them | they are in the way like walls | To do |
| Start of stages 1 to 4 | some way into the stage | at its very beginning, 350 to 990 pixels earlier | To do |
| Stairs across stage 2 | the way ends there | one walks past in front of them | On purpose |
| Edge of the pit in the second part of stage 5 | from the floor map | set by hand | To do |
| Reach of one or two of Cyclops's blows | not measured | estimated | Unsure |
| Dazzler's throw | hardly ever happens | never happens | To do |
| Score | Konami's points | points made up for this version | To do |

## Sound

| | Arcade | Here | Mark |
|---|---|---|---|
| Drum hits | 8,626 in all songs together | 1,694 left out (20%): too few voices | Console limit |
| Sampled instrument notes | 14,286 | 3,887 left out (27%): too few voices | Console limit |
| Samples | higher quality, more at a time | 11 kHz or 5.5 kHz, four at a time | Console limit |
| End of a song | fades out | stops at once | To do |
| Balance between music, drums and voices | Konami's | measured only; nobody has compared it by ear | To do |

## Around the game

| | Arcade | Here | Mark |
|---|---|---|---|
| While nobody plays | story, demonstration play, table of scores | the story and the title, over and over | To do |
| Hero select | bold letters, frame of thin lines | same layout, plainer letters and frames | To do |
| Start of the game | coins | none needed. A on the title picks the first stage, which the arcade doesn't offer | On purpose |
| Speed with two players | full | 2 to 3 frames in 100 are lost | To do |

## Not known

Whether it runs through on a real console. The first version did on an Analogue Mega SG, with some distortion in the sound, and froze on a Sega
Nomad. The likely causes have been removed since, but emulators (PicoDrive; BlastEm for a short look) don't show these faults, and nobody has
tried the new version on a console yet.

## The same as the arcade

Story scenes, their timing and speech, length and order of the stages, who appears when, the bosses and their order, health, guard, damage, mutant powers and what they
cost, walking and jumping speed, walls and obstacles, combos, sound effects and which move makes them. These were read from the arcade's program or recorded from it.
Colours, voices and numbers of enemies are the exceptions listed above.
