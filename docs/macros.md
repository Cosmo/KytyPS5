# Macros

Button presses for a game from a text file: unattended test runs, and replays of recorded play. The UWP app only.

## Switching it on

- Settings › Testing › **Macros** (off by default), or `"macros": true` in `kyty-uwp.json`. Off: no file is read, and View + Menu + both bumpers opens the game menu as View + Menu does.
- It applies when a game starts.

## Files

- Folder `_Macros` in the data folder, next to `_Patches` (on the Xbox, for example, Development Files `KytyPS5\Data\_Macros`).
- `<TITLE_ID>.txt` or `<TITLE_ID>`: that game only (the title ID as in the library, for example `PPSA01234`; not case-sensitive).
- `default.txt` or `default`: every game without its own file. A game's own file replaces `default`; they are not merged.
- If a name exists with and without `.txt`, the `.txt` file is used and the log says the other was ignored.
- UTF-8 text. Files over 64 KB are not read (logged).
- Files ending in `.recorded.txt` never run by themselves (see Recording); rename one to run it.

## Time

- Game time starts at the game's first presented frame. Nothing runs before it, so building pipelines before the start does not shift a file.
- Written as seconds `32s`, `1.5s`, `120ms`, or minutes `1:50`, `1:53.5`.

## Syntax

### Header

- The first line that is not empty or a comment should be `version 1`. Without it, or with a version the app does not know, the file is read as version 1 and the log says so. Only a line the app cannot read stops a file.

### Lines

- One command per line. `#` starts a comment, also at the end of a line. Empty lines are ignored.
- Commands and button names ignore case. Text in quotes is matched exactly, case included.
- Blocks close with `end`. Indentation is optional; between words any number of spaces or tabs is one separator.

### Buttons

`cross`, `circle`, `square`, `triangle`, `l1`, `r1`, `l2`, `r2`, `l3`, `r3`, `options`, `touchpad`, `up`, `down`, `left`, `right`.
Several at once: joined with `+` (`l1+r1`). `l2` and `r2` are full presses.

### Commands

| Command | Meaning |
|---|---|
| `cross 0.12s` | press for the duration, then let go (the file waits meanwhile) |
| `l1+r1 0.5s` | press together |
| `hold cross` / `release cross` | press and keep pressed / let go (for overlapping presses) |
| `release all` | let go of all buttons and both sticks |
| `wait 0.5s` | pause |
| `wait until <condition>` | pause until the condition holds |
| `... within 2:00` | after `wait until` or `loop until`: give up after that long, log it, go on |
| `at 1:50` | pause until that game time (goes on at once if it has passed) |
| `l_stick@+000+100` | left stick at x 0, y +100 until changed (`r_stick@...` the same) |
| `l_stick@-075+000 0.75s` | stick there for the duration, then let go |
| `loop` ... `end` | repeat until the game ends |
| `loop 10` ... `end` | repeat 10 times |
| `loop until <condition>` ... `end` | repeat until the condition holds; the loop ends the moment it does, also in the middle of a pass |

Stick values: -100 to +100, three digits with a sign; x left to right, y down to up. A stick the file sets replaces the controller's stick until the file lets go of it.

### Conditions

| Condition | Holds when |
|---|---|
| `32s`, `1:50` | the game time has reached it |
| `log "GAME OVER"` | a line of the emulator's log contains the text |
| `shader 0x1a2b3c4d5e6f7081` | a draw uses that game shader (vertex or pixel; the hash as the frame dump's draw log prints it) |

`log` and `shader` count only what happens after the `wait until` or `loop until` starts.

`until` ends its wait or loop as soon as the condition holds (checked several times a frame), not at the end of a pass. A press the loop is in the middle of is let go at once, and anything the loop holds is let go too; sticks the loop set stay where they are.

### Examples

**Through intros and menus**, as `default.txt`:

```
version 1
loop
  cross 0.12s
  wait 0.7s
  cross 2.5s
  wait 0.7s
  triangle 0.12s
  wait 0.7s
end
```

**Time, a held stick, log text**: Cross until 32 s into the game, one Triangle, then the left stick up and Cross until the game logs "GAME OVER".

```
version 1
loop until 32s
  cross 0.12s
  wait 0.5s
end
triangle 0.12s
wait 10s
l_stick@+000+100    # stays up from here on
loop until log "GAME OVER"
  cross 0.12s
  wait 0.5s
end
```

**Shaders, holds and a counted loop.** The shader hashes come from a frame dump taken at the scene (its draw log lists each draw's `vs=0x...` and `ps=0x...`); pick one that only that scene uses. The hashes here are made up.

```
version 1
loop until shader 0x7c41e2a90b3d5f68 within 5:00
  cross 0.12s
  wait 0.7s
end
wait 2s
options 0.12s
wait 0.8s
loop 2
  down 0.12s
  wait 0.3s
end
cross 0.12s
wait until shader 0x19aa0c6e72f3b041 within 2:00
l_stick@+000+100
r_stick@+060+000
loop until log "checkpoint" within 3:00
  hold square
  wait 1.5s
  release square
  wait 2s
end
release all
```

## Running

- The file is read completely when the game starts. A line that cannot be read: the log names the line and the reason, and nothing of the file runs.
- The presses go to player 1's pad, on top of the controller's. While macros are on, the overlay's Controllers panel has a Macro section: the file, and its presses and stick moves as they reach the game.
- At the end of the file everything is let go.
- The app's log (`kyty-uwp.txt`): `macros: _Macros\<file>, N lines` at the start, each `within` that gave up, `macros: done` at the end.
- Cost: a `log` condition reads the new lines of the emulator's log, a `shader` condition compares a word per draw, only while such a condition waits.

## Recording

- View + Menu + both bumpers starts a recording while macros are on; the same again stops it. The game does not see these presses. A system notification shows "Recording macro", and at the stop "Macro saved" with the file's name.
- The file: `_Macros\<TITLE_ID>.recorded.txt`, or with the time added when that exists (`<TITLE_ID>.recorded-20261128-1530.txt`). The game ending also stops and saves a recording.
- It is written in the commands above, so it can be edited and run: `version 1`, then `at` the game time of the start; presses as `hold` and `release` with `wait` between (rounded to 10 ms), and a press that overlaps nothing as `cross 0.12s`; sticks as `l_stick@...` when one moves by 5 or more, at most 10 lines a second, back in the middle as `@+000+000`; `l2` and `r2` as presses (down past half way).
- Not recorded: the touchpad, the motion sensors, other players.
- Replays drift, as loading times differ from run to run: put sync points (`wait until log "..."`, `wait until shader ...`) where something must be on screen first.

## Not in this version

Analog trigger values, the touchpad and motion sensors, players 2 to 4, variables or other conditions, image matching on the screen.
