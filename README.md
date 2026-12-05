# nx2-flow

> [!WARNING]
> **Experimental, in a very early phase of development: not recommended for daily use yet.** A game started through nx2-flow can
> freeze the console, and the only way out is a hard reset. After each one, kaiHEN has to be started again through the FS
> exploit, which is itself risky for the console. Use it at your own risk. No warranty: the authors take no responsibility for
> any damage or loss (console, card, saved data, account).

> [!IMPORTANT]
> **Use dumps of games you own, made by you.** No game, key or console file is part of this project, and none will be provided.

A launcher for games kept on the card: a shelf of your games, in the manner of WiiFlow. Since 0.3.0 a game starts **through
kaiHEN's LayeredFS**, in place of a title installed on the console, as on its own console (below); the earlier way, a loader
that runs a Switch 2 game straight from its NUP file, is still there. Nothing is built for each game on a computer.

![The shelf, on the console: seven cases with no cover yet](docs/shelf.jpg)

*The shelf as the console shows it (the style it starts with, of nine), with stand-in games that have neither a name nor a cover.*

**Work in progress.** It has been tried with few games and one setup (kaiHEN 20261117.1). Starting games through LayeredFS is new
in 0.3.0 and has been tried very little yet.

## This fork (itsPLK/nx2-flow)

This is a fork of [Olmectron/nx2-flow](https://github.com/Olmectron/nx2-flow), kept up to date with it. Its releases are built by
GitHub Actions (`.github/workflows/release.yml`) from this repository alone, the service stand-in included.

> [!IMPORTANT]
> **Use the official kaiHEN only, not a fork of it.** This fork is made and tried with the official release
> **kaiHEN 20261201.1** (its `kaihen/system.json`: libounce 20261127-1, ouncevk 20261123.1-1), and the stand-in is built against
> that release's libkaihen (20261201.1). Starting games through LayeredFS, saves on the card and the service stand-in all work
> with it, and what is said below to have been tried was tried that way. The parts of this README that ask for the nx2 fork's kaiHEN files (its modified HEN) come from
> upstream; what only those files do (games from a USB drive or a PC, *Nothing moved*, *Whole RomFS*) isn't there with the
> official kaiHEN.

What it changes:

**Switch 2 Editions of Switch 1 games** (tried: Kirby and the Forgotten Land – Nintendo Switch 2 Edition + Star-Crossed World,
which now runs)
- *Told apart:* a Switch 1 title with a Switch 2 Edition is taken as an enhanced edition by its control data (the console keeps a
  Switch 2 form of it, `GetApplicationControlData2`), so its game goes in the `04…` folder kaiHEN reads, and it is no longer
  offered as a donor to Switch 1 games, which its process doesn't run.
- *Unpacked whole:* in such a NUP the game package holds the Switch 2 program (`04<id>001`), and an upgrade pack, the added
  content `01<id+0x1000>001`, holds Switch 2 files. The upgrade pack's files are now laid over the game package's. That's
  needed both ways round: in Kirby the package has only the Switch 1 files and the pack is the whole Switch 2 RomFS; in Super
  Mario Bros. Wonder the package is whole and the pack a part of it.
- *Play statistics:* the game asks AM how long its user played its Switch 1 title (`IApplicationFunctions` 110/111). In another
  title's place that is refused (2128-0500) and the game ends; the stand-in answers "never played" instead.

**NUP unpacking**
- A table of contents with a folder's child count written as 0 (Kirby's romfs folder: 9386 files left out) is put right.
- An unpacking that finds no game files stops with an error, instead of writing an empty folder and deleting the NUP.
- Every other added content is unpacked into `aoc/<id>.bin` (one RomFS image each, for the stand-in to serve; on a FAT32 card
  one of 4 GB or more is left out, and the log says so).
- A log of each unpacking: `/nx2-flow/unpack-log.txt`.
- Folder names: characters the console's card refuses in a folder name (`–`, `—`, `’`, `ß`) are written as ASCII, and a name
  the card still refuses gives way to the title's ASCII alone. The game card dump and the USB/PC games name their folders the
  same way.

**NSP files**
- An NSP holding the game with its update (some Switch 1 dump tools make them, with a ticket of each) is listed as the game,
  "NSP with its update", and unpacked with the update over it. It was taken for an update and refused before.

**The service stand-in, built here** (`standin/`)
- Its source is in this repository (it came from the nx2 fork of kaiHEN, branch `nx2-20261201`, `standin/` at `b1f31b5`). It
  builds against the official libkaihen of ounce-devkit, so it needs no kaiHEN fork. Unchanged, that source gives the same file
  as the upstream release. The release zip's `standin.nso` is built from it, not taken from `menu/standin.nso` (upstream's
  build, kept as it is).
- *Device saves* (a game's save of the console, not of a user) are served from the card too (`<saves>/device`). Without it, a
  title without that permission had the game closed as it started (2002-6400; tried with Nintendo Switch Sports Resort, which
  now runs and saves).
- *Other games' saves:* a game may read the saves of other programs, its `main.npdm`'s list. In another title's place the
  system refuses those the title isn't permitted (2002-6400), and the game ends; the stand-in answers "not there" instead
  (2002-1002), as for a game never played, and the game goes on without them. Tried with Pokémon Pokopia, which reads the saves
  of thirteen Pokémon games and closed about a minute in, with a save brought from the console's own copy of the game; it now
  runs.
- *Added content* from the card: `aoc:u` is the stand-in's own, and a game opening one of its images (`fsp-srv` 202) reads
  `aoc/<id>.bin` (not tried on a console yet).
- *A log* of each start: `/nx2-flow/<title id>/standin-log.txt` (the services the game asked for and what was said, the
  stand-in's answers, every request the system refused).

**After a game ends**
- The console's error reports written while a game ran through LayeredFS are collected at the menu's next start:
  `/nx2-flow/<title id>/crash.txt` (each report in words, with the fields that identify the console, its network or its user
  left out: the one to share) and `reports/NN.bin` (as the system wrote them: keep those to yourself). `layered-log.txt` says how
  many there were.

**Other**
- When the menu runs over the donor title itself, it no longer restarts that title in place (that call never returned and the
  menu stayed on "Putting the game in place"): the game is set up, and the menu says to close the title and start it from HOME.
- `tools/docker-build.sh` builds the menu and the stand-in in Docker, with no devkitPro on the computer (`send` puts them on the
  console by FTP).

**Pull requests of upstream merged here** (open upstream on 2026-12-04, not merged there yet; built and their host tests run,
not tried on a console yet)
- Game loader: [#91](https://github.com/Olmectron/nx2-flow/pull/91) no write to a read-only slot when `noplt` is on;
  [#87](https://github.com/Olmectron/nx2-flow/pull/87) a game with no added content isn't told of the donor's;
  [#99](https://github.com/Olmectron/nx2-flow/pull/99) modules with 2 GiB or more of BSS, and the loader's room grown when a
  game needs it; [#92](https://github.com/Olmectron/nx2-flow/pull/92) control.nacp's StartupUserAccount respected;
  [#76](https://github.com/Olmectron/nx2-flow/pull/76) SDK 20's two-argument `LookupGlobalManual`;
  [#86](https://github.com/Olmectron/nx2-flow/pull/86) a module with more than 165 system calls;
  [#83](https://github.com/Olmectron/nx2-flow/pull/83) the loader's own code hidden from the game's memory queries (SDK 20);
  [#96](https://github.com/Olmectron/nx2-flow/pull/96) a NUP file's table of contents held to its own size;
  [#90](https://github.com/Olmectron/nx2-flow/pull/90) the log waits for the card only when diagnostic logging is on.
- Menu: [#72](https://github.com/Olmectron/nx2-flow/pull/72) LayeredFS on or off read from kaiHEN's `kaihen.ini`;
  [#73](https://github.com/Olmectron/nx2-flow/pull/73) an enhanced edition told by its program's id, not its code's first word
  (a ZBIC-compressed Switch 1 game was taken for one).
- [#100](https://github.com/Olmectron/nx2-flow/pull/100): the menu's host tests run by GitHub Actions on every push and pull
  request.
- Not taken: [#85](https://github.com/Olmectron/nx2-flow/pull/85) (this fork names folders its own way, above) and
  [#89](https://github.com/Olmectron/nx2-flow/pull/89) (the game's main thread stack; waiting for it to be tried).

**Known problems**
- Super Mario Bros. Wonder – Nintendo Switch 2 Edition starts, but freezes on the "Playing while Online" screen, as its video
  starts with sound: the whole process stops, no error report is written, and closing it hangs the console. Not solved.
- Added content served by the stand-in hasn't been tried on a console.
- Local wireless play goes out under the donor's local communication id, not the game's: the system takes it from the running
  title's control data. A console running the game itself doesn't find such a session, and the game's own id is refused
  (2203-0097), so the stand-in can't change it. Two consoles running the game through nx2-flow over the same donor should see
  each other (not tried).

## New in 0.7 (a pre-release): games from a USB drive or a PC

> [!CAUTION]
> **HIGHLY EXPERIMENTAL. TRY IT AT YOUR OWN RISK.** Tried on one console, with few games. It needs modified kaiHEN
> files. The authors take no responsibility for any damage or loss (console, card, drive, saved data, account).

- **[Games from a USB drive](docs/wiki/Games-from-a-USB-drive.md)**: the shelf lists the game folders of a USB drive,
  and a game's files are read from the drive as it runs.
- **[Games from a PC](docs/wiki/Games-from-a-PC.md)**: the same from a computer on the local network, which serves them
  with the **[companion](https://github.com/Olmectron/nx2-flow-companion/releases)** (its Serve games page, 0.6.0). A
  network cable is advised; Wi-Fi works, with its risks.
- Both are chosen in **Settings > Games from**, and both need **the nx2 fork's kaiHEN files** (`kaihen/bin/hen/main` and
  `kaihen/bin/ro/main`), in a zip attached to the [release](https://github.com/Olmectron/nx2-flow/releases). Without them
  the menu works as before, from the SD card.
- They suit games of the first Switch above all (about 50 MB/s was measured over a network cable); some Switch 2 games
  work, loading slowly.

## New in 0.4

- **Drawn by the GPU** at 60 frames a second, with more games on each side; the earlier drawing in software is the fallback
  (older kaiHEN, or Settings > Renderer).
- **Styles**: the shelf's look and layout are files (`style.json` + `layout.js`), 24 built in (flows, grids that arrange games in
  pages, lists, detail styles, retro ones with 3D cartridges, menus in the manner of well-known consoles' own) and your own in
  `/nx2-flow/styles/`. Backgrounds (pictures, GIFs, waves, grids...), buttons placed anywhere with their own actions, 3D models,
  fonts, a cursor, sounds and music. L and R go through the ones turned on in Settings > Styles.
- **Views and folders**: Switch 2, Switch 1, homebrew, all, or the games you pick; folders in the grid styles, made on the shelf
  (A on an empty place) and filled by carrying a game onto them, with a colour or a picture of their own. Homebrew programs are
  listed and started too.
- **Sounds**: the menu's own as it is used, and a style's own effects and music (Settings > Sounds, Music).
- **The Joy-Con 2 as a pointer** and **the touch screen**: tap, slide, hold a game to move it.
- **Back up a game card** to an XCI file, or straight into a game folder for LayeredFS.
- A **companion program** for the computer ([download](https://github.com/Olmectron/nx2-flow-companion/releases/latest)): see [The companion program](#the-companion-program) below.

The guides are in [`docs/wiki/`](docs/wiki/Home.md): using the menu, settings, views and folders, LayeredFS and its risks, and
everything a style can say ([Styles](docs/wiki/Styles.md), [a style's files](docs/wiki/Style-files-guide.md)).

| | | |
|:-:|:-:|:-:|
| [![Coverflow](docs/images/thumbs/coverflow.jpg)](docs/images/coverflow.png)<br>Coverflow | [![Channels](docs/images/thumbs/channels.jpg)](docs/images/channels.png)<br>Channels | [![Glass](docs/images/thumbs/glass.jpg)](docs/images/glass.png)<br>Glass |
| [![Boxes](docs/images/thumbs/boxes.jpg)](docs/images/boxes.png)<br>Boxes | [![Cartridges](docs/images/thumbs/cartridges.jpg)](docs/images/cartridges.png)<br>Cartridges | [![Super](docs/images/thumbs/super.jpg)](docs/images/super.png)<br>Super |
| [![Details](docs/images/thumbs/details.jpg)](docs/images/details.png)<br>Details | [![Pastel](docs/images/thumbs/pastel.jpg)](docs/images/pastel.png)<br>Pastel | [![Cards](docs/images/thumbs/cards.jpg)](docs/images/cards.png)<br>Cards |
| [![A folder, open](docs/images/thumbs/folder-open.jpg)](docs/images/folder-open.png)<br>A folder, open | [![Settings > Styles](docs/images/thumbs/styles-screen.jpg)](docs/images/styles-screen.png)<br>Settings > Styles | [![The Joy-Con 2 as a pointer](docs/images/thumbs/pointer.jpg)](docs/images/pointer.png)<br>The Joy-Con 2 as a pointer |

*Pictures from the menu's PC preview, with stand-in games.*

### Make your own style

1. On the console, **Settings > Styles**, pick the built-in style closest to what you want and press **X**: it is copied to
   `/nx2-flow/styles/<id>/` as your own.
2. Edit its two files on the card (by SD card or FTP): `style.json` (colours, backgrounds, texts, buttons, cursor, sounds,
   music, models) and `layout.js` (where each game goes). Put its pictures, GIFs, sounds and models in the same folder.
3. Press **Y** in Settings > Styles to load it again, and look at it with L and R.
4. Something wrong? `/nx2-flow/style-log.txt` says what and where; the menu falls back to the style it had.

The whole format is in [Styles](docs/wiki/Styles.md) (every key of `style.json`), [Style layout.js](docs/wiki/Style-layout-js.md)
(what `layout(ctx)` gets and gives) and [Style models](docs/wiki/Style-models.md); [a style's files](docs/wiki/Style-files-guide.md)
has the formats and sizes of pictures, GIFs, models, sounds and music, and the same steps in more detail. A style zipped with its
folder can be installed with the companion program.

## The companion program

### ⬇️ [Download nx2-flow companion](https://github.com/Olmectron/nx2-flow-companion/releases/latest) · [its guide, with pictures](docs/wiki/Companion-app.md)

**nx2-flow companion** is a program for your computer (Windows, macOS and Linux; a normal double-click program, nothing else to
install) that prepares the menu's card and sends it what it needs, with the card in a reader or over FTP to the console:

- **Pictures from SteamGridDB**, by hand or for every game at once, following the styles you have on: full case wraps (front,
  spine and back), covers, square icons and backgrounds (your own SteamGridDB key, kept on your computer).
- **Your games** as the menu lists them (NUP, NSP, XCI, game folders, homebrew), with the pictures each one has.
- **Styles**: turn them on and off in the L/R cycle, choose the one in use, see each one's preview, install one from a `.zip` or a
  folder, remove it; a style's sounds can be made smaller (IMA ADPCM) as it is installed. The styles people share at
  [nx2-flow-styles](https://github.com/Olmectron/nx2-flow-styles) are installed from here too, and yours can be shared.
- **Views and folders**: edit them, and give a folder its picture (a file, a game's icon, or one from SteamGridDB).
- **The menu's settings** (`menu.cfg`), and a queue of what is sent, with its progress.
- **Unpack (LayeredFS)**: a NUP, NSP or XCI made into the game folder the menu starts through LayeredFS, and sent to the card in a
  reader, by FTP or to the menu's own receiver (an NSP or XCI needs your own console's `prod.keys`, which stays on your computer).
- **Compress NUP**: a NUP file repacked as LZ4B, which the game loader reads a piece at a time. The format and the original
  repacker are [hellmew](https://github.com/hellmew)'s work ([#69](https://github.com/Olmectron/nx2-flow/pull/69)): thank you!

## The two programs

| folder | program | what it is | license |
|---|---|---|---|
| `menu/` | `nx2-flow.nro` (Switch 2) | The shelf: lists the games of a folder (NUP and NSP files, game card dumps, game folders) with their covers or icons, starts them through LayeredFS (unpacking a file once for it), each game's options (how it starts, the title it runs in place of, mod set, slot of saved data, advanced settings), receives files from a computer. | GPL-2.0-or-later |
| `loader/` | `nx2-game.nro` (Switch 2) | The game loader: runs one NUP file. Started by the menu. | MIT (Zstandard's decoder in `third_party/`: BSD) |
| `standin/` | `standin.nso` (a module put in a game's code) | The service stand-in: answers a service the title doesn't allow with nothing, so that the game isn't closed for it. Built from [`standin/`](standin/) here (in this fork; it came from the kaiHEN fork's [`standin/`](https://github.com/Olmectron/kaihen/tree/nx2-20261201/standin)). | GPL-2.0-only |

The menu is built from the interface of [toronja](https://github.com/Olmectron/toronja), hence its license.
The loader is the runtime of [nx2-relink](https://github.com/Olmectron/nx2-relink) with no game built into it.

`docs/layout.md` says what is where on the card and how the programs talk to one another.

## On the card

The two programs, built, are in the [latest release](https://github.com/Olmectron/nx2-flow/releases/latest): unzip it onto the
card's root.

```
/switch/nx2-flow/nx2-flow.nro      the menu (what the homebrew menu shows)
/switch/nx2-flow/nx2-game.nro      the game loader
/nx2-flow/standin.nso              the service stand-in (kaiHEN 20261201 or later; below)
/nx2-flow/games/                   your NUP files (another folder can be picked in the menu)
/nx2-flow/covers/                  covers
/nx2-flow/<title id>/              one folder for each game: saved data, logs, mods, settings
```

Open the homebrew menu over a game (hold R while starting it), start **nx2-flow**, pick a game.

## Through LayeredFS: the new way to start a game

> [!IMPORTANT]
> **In this fork: use the official kaiHEN (tried with 20261201.1), not a fork of it** (see [This fork](#this-fork-itsplknx2-flow)).
> Upstream's note follows.
>
> Needs **kaiHEN 20261201 or later with the modified HEN** attached to each release (a fork of kaiHEN's HEN: one file,
> `sd:/kaihen/bin/hen/main`, in a build for the official 20261201 and one for Civ-Autoloader's 20261201.2). This version's
> compatibility comes from both: 20261201 serves the title's `main.npdm` with the game's own header, and the modified HEN reads
> the game's files and mods where they are. An earlier kaiHEN (20261128.1 at least) still starts games the earlier way, with
> fewer of them running. The menu asks kaiHEN when it opens; with an older kaiHEN, or with LayeredFS turned off, a NUP file
> starts with the game loader as before, and the menu says so.

kaiHEN's LayeredFS serves a game's code and files from the card in place of a title installed on the console. A game started
this way runs with its own code, graphics driver and shaders: nothing of it is relinked or translated. It is how games start by
default.

**Going back to the earlier way.** Settings (the gear) > **Start games**: *With the game loader*. A game's options (Y) > **Start** says
it for one game (as the menu says, through LayeredFS, or with the game loader). A game folder, an NSP file and a game card dump
start through LayeredFS only; a NUP file can start either way.

**What it takes from your files.** LayeredFS reads a game folder (its program, `exefs/`, and its files, `romfs.bin`). The menu
makes one the first time a game is started, after asking:

| on the card | what the menu does |
|---|---|
| a NUP file | unpacks it once into a folder (the game and its updates; added content isn't kept), then deletes the NUP file |
| an NSP file (a Switch game) | unpacks it with your console's keys, `/switch/prod.keys` (Lockpick_RCM writes it there), with its update's NSP when it is beside it; then deletes them |
| a game card dump (`.xci`) | the same; a card of several games asks which one, and is kept |
| a game folder | nothing: copied from a computer, or one of nx2-layered's (`/nx2/<name>/`), it is read where it is |

On a FAT32 card a `romfs.bin` of 4 GB or more is written as a folder of parts (kaiHEN 20261201 or later; not tried on a FAT32 card yet). A game on the card twice (its folder and its file) is shown once;
starting it asks whether to delete the file, and Settings > **Check for duplicates** lists them all to delete at once.

### The title it runs in place of (the "donor")

The console starts an installed title, and kaiHEN gives it the game's code and files: the title is the game's donor. The console
knows the game as that title, so:

- **The donor must be of the game's kind.** A native Switch 2 game runs in place of a native Switch 2 title; a Switch 2 Edition
  (or a Switch game whose update brings Switch 2 improvements) in place of a Switch 2 Edition first, else of any 64-bit
  Switch game: a Switch game never needs a Switch 2 title; a Switch game in place of a Switch game, and a 32-bit
  Switch game in place of a 32-bit one (the console can't say which installed titles are 32-bit, so such a title is chosen by
  hand, after a warning).
- **The game has the donor's description** (its permissions, its memory): a game that asks for something the donor hasn't may
  not start.
- **Which donor.** A game's options (Y) > **In place of**: *Automatic* (the title the homebrew menu was opened over when it is of
  the right kind, else another that can start now, the game itself last), *the title the menu is opened over*, *at random*, or
  one title. **May replace its own copy** says whether the game may run in place of its own installed copy (it then gets that
  copy's update, add-on content and saves).
- **Saves on the card** (a row of the game's options and of the screen before its start; on by default. It needs the row *Service stand-in*, on by default too: set that one to Off for a game that closes with an error as it starts). The game reads and
  writes its saves straight in its slot on the card, through the service stand-in module (`/nx2-flow/standin.nso`), and the
  donor's saves on the console are never touched; nothing is swapped. It takes kaiHEN 20261201 or later with the modified HEN,
  and isn't used for a 32-bit game. A card has no journal as the console's saves have: a game closed in the middle of a save
  can leave it half written. Only the account's saves are served this way.
- **Saves, the earlier way** (the row set to Off, for a game that has trouble saving, or when the above can't be used): the
  game saves into the donor's saves. Each time it starts, the donor's saves (every user's) are copied to the
  card, and each user's is given the game's own from the card; the next time nx2-flow is opened, the game's are copied back to
  its slot and the donor's own put back. The saves are the same files either way, so the row can be changed at any time. The donor's saves are also kept once, the first time it is used, in
  `/nx2/.donor-saves/<title>/` (shared with nx2-layered). **Back up your saves before using this.** Don't play the donor as
  itself before opening nx2-flow again.
- **Start settings.** Before a game starts through LayeredFS, a screen shows what the start will do: the donor, the slot of
  saves, and any warning of the donor's save. It has *Don't show this again*; **X** on the shelf opens it at any time, and B
  goes back to the shelf. What it changes is nx2-flow's own settings of the game, not nx2-layered's.
- **A donor's save smaller than the game asks**, or a game whose save size isn't known (no control data: taken from its saves
  on the card when it has some), is said before it starts: it can start all the same, or the donor's save be enlarged first (a
  red question: it can't be undone; each save is copied first).
- **In place of itself** (its installed copy) the game plays with the console's own saves, untouched, unless a slot is chosen
  for that on the start settings screen.
- **A donor on a game card that isn't in** is set up all the same, and the menu says what to do (close this title, insert the
  card, start it from HOME); X there opens the game's start settings, to choose another donor.
- **Slots of saved data** through LayeredFS are one save for each user, kept apart from the game loader's; the slots screen can
  copy a game's saves of the game loader (earlier versions) into a slot, for each user.
- **Mods** (the game's mod set) are copied, never moved, where LayeredFS reads them (`/kaihen/contents/<title>/romfs/`), and
  deleted again when everything is put back; the set's `Code/` is the game loader's and isn't taken.
- **Titles' main.npdm** are read through kaiHEN's fsp-ldr (bits, system resource size, ACI services; a copy in `/nx2/.npdm/`):
  a Switch 2 Edition runs in place of a Switch 2 Edition only, a title that keeps less system memory than the game asks isn't
  taken (unless *Whole RomFS* gives the game its own), and a title that doesn't allow a service the game uses is warned of.
- *Name filter stand-in*: a game folder with nx2-layered's `ngc-sdk.nso` gets it as its `sdk` while it runs (game.cfg `ngc=off`
  turns it off).
- *Whole RomFS* (Settings, or per game; on by default): writes an empty `romfs.whole` next to `romfs.bin` before the start, for a kaiHEN fork
  that mounts `romfs.bin` as the full RomFS instead of per-file overrides, and `exefs/main.npdm.srs.<hex>` with the game's own
  system resource size. Stock kaiHEN ignores both. kaiHEN 20261201's own mark, `romfs.replace`, is made too.
- *kaiHEN 20261201*: the title's own `main.npdm` (its copy in `/nx2/.npdm/`) is put in the game's code with the game's system
  resource size and main thread stack where they are larger, which 20261201 serves since its signed part and permissions are the
  title's (the game's own `main.npdm` is set aside meanwhile). A 32-bit game gets the title's with its own flags (32-bit, its
  address space), so it may run in place of a 64-bit title too, after the 32-bit ones (not yet tried on a console). *Service stand-in* (game.cfg `standin=off` turns it off): the
  module `/nx2-flow/standin.nso` (built from `standin/` here) goes into a free `subsdk` slot, so that
  a service the title doesn't allow is answered with nothing instead of closing the game; graphics, input, files and sound are
  never stood in for.
- *Nothing moved* (the nx2 fork of kaiHEN 20261201 only): its HEN reads `nx2.ini` in the title's place, which names where the
  game's `romfs.bin`, its layer, its `romfs/` and its mods are; the menu writes that instead of moving or copying them, and
  removes it when the game is put back. Only the code is moved.

What a start did is in `/nx2-flow/<title id>/layered-log.txt`; what putting it back did, in `/nx2-flow/layered-restore.txt`.
`docs/layout.md` has the details.

## A FAT32 card: a game in parts

A card formatted as FAT32 takes no file of 4 GB or more. Cut the NUP file in parts on the computer, with a tool you already
have, and copy the parts to `/nx2-flow/games/`: the menu shows them as one game and the loader reads them as the one file they
were. Nothing has to be joined again, and no special tool is needed.

| With | How | What it makes |
|---|---|---|
| 7-Zip (Windows) | in 7-Zip's own window: select the file, **File > Split file...**, size `4000M` | `Game.nup.001`, `Game.nup.002`, ... |
| `split` (Linux, macOS, Git Bash) | `split -b 4000m Game.nup Game.nup.` | `Game.nup.aa`, `Game.nup.ab`, ... |
| HJSplit and the like | Split, 4000 MB | `Game.nup.001`, `Game.nup.002`, ... |

What is taken for one game's parts: files that share a name and differ in a numbered ending, numbered one after the other
from 0 or 1.

```
Game.nup.001  Game.nup.002  ...      a number as the last ending (also .00, .0, .1)
Game.nup.part1  Game.nup.part2       "part" and a number
Game.nup.aa  Game.nup.ab  ...        letters, after ".nup"
Game.nu0  Game.nu1  ...              the ending's last letter made a number
Game.part1.nup  Game.001.nup         the number before the ending
Game/00  Game/01  ...                nameless parts in a folder of the game's own: the folder is the game
```

The parts may be of any size under 4 GB, and need not be of one size. They can be in the games folder itself or in a folder of
their own inside it; folders are looked into. A game whose part is missing isn't started: its log says which file is not
all there.

A file sent to the menu's own receiver (its Transfer screen) is cut the same way by the menu when the card can't take it
whole; `split=<MB>` in `/nx2-flow/menu.cfg` makes it cut every larger file in parts of that size.

## Your own cover

Any picture can be a game's cover: put it on the card, named by the game's title id.

```
/nx2-flow/covers/<title id>.jpg         the front only
/nx2-flow/covers/full/<title id>.jpg    the whole wrap: back, spine and front, left to right
```

- The title id is 16 hex digits: the name of the game's folder in `/nx2-flow/` (it is made the first time the game is started).
- `.jpg`, `.jpeg` or `.png`. With both a front and a wrap, the wrap is shown.
- The picture is fitted to the case, so its shape matters more than its size: a front is about 0.615 as wide as it is tall
  (500 × 813, say), a whole wrap about 1.3 times as wide as it is tall (1300 × 1000).
- A game with no cover stands as a case made of its own icon and name.

The menu's Transfer screen takes the file from a computer; `menu/README.md` has the other way to get covers (GameTDB).

## What to know

- **Which game the homebrew menu is started over matters.** To the console the running program is that game, and has what that
  game may have: its memory for graphics, its "system resource", the services it may open. The loader stands in for the services
  a game can run without (network, online data, amiibo and the like) and says so in the game's log; it can't for the rest. The
  surest host is the same game, and a Switch 2 game needs a Switch 2 game as its host (a Switch game's has too little memory).
  A user's table of what each host has is in [issue 5](https://github.com/Olmectron/nx2-flow/issues/5).
- **Not every game runs.** The console's loader service maps seven modules for one program. A game with more, or one that
  loads modules of its own as it runs, has the ones that allow it made into one by the loader; a game that still doesn't fit
  needs a port made for it with nx2-relink.
- **Updates and add-on content.** A NUP file that holds the game with its update and its add-on content is read as one: the
  update is laid over the game, and the add-on content is given to the game as the console would give it.
- **Mods.** A file put in the game's folder under `mods/`, at the path it has inside the game, is what the game gets in place of
  its own. More sets go in `modsets/<name>/`; the menu picks which is in use. For a start through LayeredFS, each folder of
  `modsets/` is also a row of the game's options and of the screen before its start (**Mod: <name>**): check several, and they
  are laid over the game's files together, in the order of their names (a file two have is taken from the later one).
- **Slots of saved data.** Each slot is a folder of the game's own saved data; the menu makes, copies and picks them.
- **Patches of the program.** IPS and IPS32 patches go in the game's folder under `exefs_patches/`, each named by the build
  id of the module it is for; the game's log has every module's build id.
- **The menu's own checks.** The top of the screen says which game the homebrew menu was started over and what that host has.
  A game's options show its last log and its crash report, and X there checks the NUP file: that it is all there, and what
  it holds. A file that looks broken is said before the game is started.
- **When a game ends badly**, its folder has `crash.txt`: the file to send with a report.

## Building

Each folder has its own README. In short: devkitPro (devkitA64), ounce-devkit (libounce) for the two programs, Python 3.10 or newer for the loader's build script.

## Contributing

New to this? [`docs/help-with-an-ai.md`](docs/help-with-an-ai.md) takes you from an empty card to a good report or pull
request, step by step, and has a block of instructions to give an AI assistant so that it can guide you.

Pull requests are welcome, for the menu and for the loader alike: both are this repository's own source. What helps one get in:

- Say what it was tried with (the game by its title id, the host, docked or handheld) and attach the lines of `log.txt` or
  `crash.txt` that show the before and the after.
- Keep to what the change is for. A change for one game runs in every other one too: say what it does to a game that
  doesn't need it.
- No game's file, key or console file in a pull request or an issue, and no link to one.

The loader's runtime (`loader/runtime`) is shared with [nx2-relink](https://github.com/Olmectron/nx2-relink): a fix made there is
brought here, and one made here may go there.
