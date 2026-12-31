# Jawaka

Jawaka is the UMRK launcher stack built on Catastrophe. The normal entrypoint is
`jawakad`, a long-lived coordinator that owns scanning, launch requests, platform
control, process handoff, and the IPC socket. The foreground UI processes are
`jawaka-launcher` and `jawaka-menu`.

Primary targets are xylem boards: Miniloong Pocket 1 (`mlp1`) and Anbernic RG
DS Plus (`rgdsplus`). macOS remains the fast local preview loop with a
generated mock SD-card tree.

## Translations

[![中文](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.zh_CN.percent&suffix=%25&label=%E4%B8%AD%E6%96%87&color=blue)](i18n/) [![Français](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.fr_FR.percent&suffix=%25&label=Fran%C3%A7ais&color=blue)](i18n/) [![Español](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.es_MX.percent&suffix=%25&label=Espa%C3%B1ol&color=blue)](i18n/) [![Tiếng Việt](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.vi_VN.percent&suffix=%25&label=Ti%E1%BA%BFng%20Vi%E1%BB%87t&color=blue)](i18n/) [![Русский](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.ru_RU.percent&suffix=%25&label=%D0%A0%D1%83%D1%81%D1%81%D0%BA%D0%B8%D0%B9&color=blue)](i18n/) [![Deutsch](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.de_DE.percent&suffix=%25&label=Deutsch&color=blue)](i18n/) [![Nederlands](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.nl_BE.percent&suffix=%25&label=Nederlands&color=blue)](i18n/) [![한국어](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.ko_KR.percent&suffix=%25&label=%ED%95%9C%EA%B5%AD%EC%96%B4&color=blue)](i18n/) [![日本語](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.ja_JP.percent&suffix=%25&label=%E6%97%A5%E6%9C%AC%E8%AA%9E&color=blue)](i18n/) [![Português](https://img.shields.io/badge/dynamic/json?url=https%3A%2F%2Fraw.githubusercontent.com%2FUtility-Muffin-Research-Kitchen%2FJawaka%2Fmain%2Fi18n%2Fcoverage.json&query=%24.languages.pt_BR.percent&suffix=%25&label=Portugu%C3%AAs&color=blue)](i18n/)

Live from [`i18n/coverage.json`](i18n/coverage.json), which `make i18n-check`
keeps in step with the committed translations, so a badge cannot claim coverage
the repo does not have. Percentages are of every extracted key, so they fall when
newly reachable strings are added rather than when a translation regresses.

Starting a language, or finishing one, is [documented for
translators](https://leaf.game/guide/translating/): take your language's file in
`i18n/` (or `i18n/leaf.pot` for a new one), fill in the empty `msgstr` lines, and
test it on the device before sending it in. Every language file lists every
string, so the untranslated ones are there to find.

## What Exists

- `jawakad` daemon with Unix-domain-socket, length-prefixed JSON IPC.
- Catastrophe launcher/menu UIs with Recents, Favorites, Games, Apps, and
  Settings surfaces.
- SQLite library database with FTS search, games, apps, recents, favorites, and
  persisted settings.
- Filesystem scanner for `Roms/`, `Images/`, and platform-guarded `Apps/`
  paks.
- Local box art, system icons, multiple launcher themes, game search, and a
  game switcher (Select on the home screen, Menu + Select in a game by default).
- Device integration on xylem (the MLP1 and the RG DS Plus) for launch
  lifecycle, brightness, volume, audio output, Wi-Fi, Bluetooth, secondary SD
  unmount, LEDs, sleep, reboot, and power off.
- SVC-1 foreground-service supervision, CTL-1 status/control IPC, declarative
  storage/suspend policy stops, process-group cleanup, and a dynamic Settings
  → Services screen.
- RetroArch helpers: `jawaka-retroarch-runner`, `jawaka-retroarchctl`, metadata
  catalog support, shared config reset, command-menu integration, and in-game
  menu flow.
- Support helpers: `jawaka-osd`, `jawaka-platformctl`, `jawaka-ledd`, and
  `jawaka-scan-smoke`.

## Build

Jawaka expects Catastrophe to be available locally. The Makefile uses
`../Catastrophe` when it exists; otherwise set `CATASTROPHE_DIR`.

```sh
export CATASTROPHE_DIR=../Catastrophe
make mockgen
make
```

Run this once after clone if system icons are missing:

```sh
./scripts/fetch-system-icons.sh
```

Device builds, for xylem, in the toolchain container. Each goes to
`build/<board>-xylem`. Stock LoongOS builds stay on the `release/0.14` branch.

```sh
make mlp1
make rgdsplus
```

Other device Makefile targets (`tg5040`, `tg5050`, `my355`) are placeholders.

## Run On macOS

The daemon-owned path is the main local workflow:

```sh
make run-daemon
```

`run-daemon` runs a short automated demo. For manual testing:

```sh
make run-daemon-interactive
```

To keep only `jawakad` running and attach UI processes yourself:

```sh
make run-daemon-only
make run-launcher
make run-menu
```

Useful smoke/debug targets:

```sh
make phase3-fixture-scan-smoke
make phase3-core-choice-smoke
```

## Stage To Device

Device staging is owned by the sibling `Leaf` repo. From `../Leaf`:

```sh
make xylem-stage XYLEM_PLATFORM=mlp1      # stage one unit over SSH
make xylem-stage XYLEM_PLATFORM=rgdsplus  # stage RG DS Plus over SSH
make xylem-zip XYLEM_PLATFORM=mlp1        # build a release zip
```

Leaf assembles Jawaka into:

```text
$SDCARD_PATH/.system/leaf/platforms/$PLATFORM/launcher/
  env.sh
  bin/jawakad
  bin/jawaka-launcher
  bin/jawaka-menu
  bin/jawaka-osd
  bin/jawaka-platformctl
  bin/jawaka-retroarchctl
  bin/jawaka-retroarch-runner
  bin/jawaka-ledd                # mlp1
  bin/jawaka-second-screen       # rgdsplus
  res/
```

## Controls

Desktop testing follows Catastrophe's default mapping:

```text
Arrows       d-pad navigation
A           face button A / select
B           face button B / back
X           search or context action
Y           refresh/rescan or secondary action
Enter       Start
Space       Select / game switcher
H           Menu
; / t       L2 / R2 tab switching
Q           desktop-only daemon shutdown
```

On xylem boards, Jawaka reads the built-in pad through its platform input proxy
and exposes it to clients as the virtual `Leaf Gamepad`.

### In-game shortcuts

Leaf's in-game actions are Menu chords. **Menu is the modifier and is fixed**;
the second button is the user's, set in **Settings -> Hotkeys & Rumble ->
Hotkeys**, which also offers Disabled.

| Action | Default |
| --- | --- |
| Game Switcher | Menu + Select |
| Screenshot | Menu + L1 |
| Recording | Menu + R1 |

Two enabled actions cannot share a button; the picker dims a button another
action holds and names the owner. Bindings are stored as symbolic names
(`l1`, `select`, `disabled`) rather than numbers, because evdev codes, SDL
indices and RetroArch joypad ids disagree about which number a button is --
`internal/platform/input_shortcuts.h` owns that vocabulary and the MLP1 input
proxy alone maps it to evdev codes.

Settings shows physical silkscreen names, not logical roles: the point of the
screen is avoiding collisions with the buttons a user bound in RetroArch, and
those are physical.

RetroArch has its own hotkeys behind its own modifier, which defaults to Menu as
well (`input_enable_hotkey_btn = "5"`) and is user-owned. **Where the two
collide, Leaf wins** -- but only when its handler actually claims the chord. An
unbound, disabled, or contextually unavailable action forwards the whole chord to
RetroArch unchanged, so a declined screenshot still reaches whatever the user
bound there.

### Game recording

Recording is off until **Settings -> Hotkeys & Rumble ->
Hotkeys -> Recording** turns it on. Menu + R1
then starts and ends a recording in RetroArch, the standalone emulators, ports
and PICO-8. `jawakad` runs `bin/leaf-recorder` from the platform folder (its own
repo; Leaf stages it), which records the screen and the game's sound into
`Recordings/<game>-<date>-<time>.mkv`.

- Leaf's in-game menu pauses the recording. An emulator's own menu is recorded,
  since `jawakad` can't tell it from the game.
- Leaving the game, the screen going off, sleep and power-off end it. Sleep and
  power-off wait until the file is whole.
- The `.mp4` files are made once no game runs, one at a time, and wait again
  when you start one. `internal/platform/game_recorder.h` has both halves, and
  `make game-recorder-test` runs them against a stand-in recorder.

## Runtime Environment

Jawaka consumes the shared Leaf runtime contract from:

```text
$SDCARD_PATH/.system/leaf/platforms/$PLATFORM/launcher/env.sh
```

Important variables:

| Variable | Purpose |
| --- | --- |
| `CATASTROPHE_DIR` | Catastrophe checkout used by local builds |
| `PLATFORM` / `DEVICE` | platform id, usually `mac` or `mlp1` |
| `SDCARD_PATH` | mock or device SD-card root |
| `SDCARD_PATHS` | colon-separated SD roots, primary first |
| `USERDATA_PATHS`, `SHARED_USERDATA_PATHS` | PATH-2 per-source durable roots, aligned with `SDCARD_PATHS` |
| `ROMS_PATHS`, `IMAGES_PATHS`, `MUSIC_PATHS`, `VIDEO_PATHS`, `APPS_PATHS` | indexed plural content roots, aligned with `SDCARD_PATHS` |
| `UMRK_RUNTIME_PATH` | runtime socket and scratch directory |
| `UMRK_PLATFORM_PATH` / `SYSTEM_PATH` | platform payload root |
| `UMRK_INTERNAL_DATA_PATH` | launcher-owned state root |
| `UMRK_LAUNCHER_PATH` | launcher bundle root |
| `UMRK_RETROARCH_BIN`, `CORES_PATH`, `INFO_PATH` | RetroArch runtime paths |
| `UMRK_RETROARCH_SHADERS_DIR` | release-managed Leaf shader source bundle |
| `UMRK_RETROARCH_USER_SHADERS_DIR` | durable RetroArch shader browser and updater root |
| `JAWAKA_THEME` | local preview theme override |
| `JAWAKA_AUTODEMO` | `1` enables the short automated run-daemon flow |
| `JAWAKA_AUTODEMO_DELAY_MS` | auto-demo delay, default `1200` |

When the complete PATH-2 lists validate, `hello-ok.features` includes
`source-paths-v2`; malformed, incomplete, duplicate, or misaligned lists keep
that capability absent even if `UMRK_ENV_VERSION=2` was inherited.

`JAWAKA_SDCARD_ROOT`, `JAWAKA_RUNTIME_DIR`, `JAWAKA_RETROARCH_BIN`, and
`JAWAKA_RETROARCH_CORES_DIR` remain compatibility aliases. New scripts and docs
should prefer the `SDCARD_PATH` / `UMRK_*` variables from the umbrella runtime
contract.

## SD Layout

Jawaka scans content from the Leaf/UMRK SD shape:

```text
Roms/<SYSTEM_CODE>/<title>.<ext>
Images/<SYSTEM_CODE>/<title>.png
Music/<artist>/<album>/<track>
Apps/<platform>/<Name>.pak/
Apps/shared/<Name>.pak/
BIOS/
  SATURN/                       # Saturn firmware
Saves/
States/
Cheats/
.umrk/<platform>/library.db
.umrk/<platform>/services-control.db
```

`services-control.db` owns persistent `Start with Leaf` intent separately from
session Run/Stop state.

`<SYSTEM_CODE>` is matched against the platform `systems.json` catalog, where
each user system has one canonical public folder plus legacy aliases in its
`patterns[]`. Alias folders (`Roms/FC` → NES, `Roms/MGBA` → GBA, …) fold into the
one canonical system, so they show as a single library; when the same title
exists under both an alias and the canonical folder, discovery keeps one entry
and prefers the canonical-folder copy. Emulator variants are a core choice under
that one system, not separate folders.

For app paks, `pak.json.platform` must match the containing platform directory
or be `shared`. Icon paths are relative to the containing `.pak` directory
unless they are absolute. Flat `Apps/<Name>.pak/` entries are ignored.

## Settings

The current Settings tree includes:

```text
Appearance       color scheme, colors, layout (list style, fonts, font size,
                 tab switching), status bar
Display & Sound  brightness, color temperature, refresh rate, black frame
                 insertion (100/120 Hz, not on a TV), volume, audio output,
                 test sound, HDMI output (TV/TV and screen/off, only on a
                 device whose OS offers it)
Lighting         MLP1 LED enable/mode/color/brightness/speed
Network          Wi-Fi scan/connect/forget
Bluetooth        scan, pair/connect, disconnect/forget
Game Art         scrape artwork (all/per-system, missing or replace-all), live
                 scrape queue, artwork-type and region priority
Accounts         ScreenScraper / RetroAchievements sign-in
General          startup tab, auto-sleep, game performance, time zone,
                 reset RetroArch config, unmount secondary SD, ADB over USB
Services         installed/retained service status, Run/Stop and persistent
                 Start with Leaf controls (hidden when no service is present)
```

System Update and About are not in the Settings tree; they live in the **System**
menu (the Menu-button popup), which also offers a library rescan and the
session/power actions (return to launcher, sleep, reboot, power off). System
Update checks both Leaf and xylem releases, downloads the files needed for the
chosen version, and stages them for xylem to install on the next restart.

Jawaka exports Catastrophe `CAT_*` appearance variables before launching
`jawaka-launcher`, `jawaka-menu`, and Catastrophe-based `.pak` apps. Apps should
consume the inherited environment rather than read Jawaka's SQLite DB.

### Suspend inhibitors

Long-running apps can acquire a daemon-owned `block-suspend` lease over the
length-prefixed JSON socket at `UMRK_DAEMON_SOCKET`. The request types are
`suspend-inhibit-acquire`, `suspend-inhibit-release`, and
`suspend-inhibit-status`. Jawaka derives ownership from Unix peer credentials,
reaps dead holders, keeps stage-1 screen blanking active, and defers only deep
suspend until the final lease is released. Status diagnostics expose holder
reasons and age, never opaque tokens.

Use `make suspend-inhibit-test suspend-inhibit-ipc-smoke` for native policy and
IPC coverage.

### The second screen

On a board with two panels (the RG DS Plus) that runs its display on both, a
pak, an emulator or a launch script asks the daemon for the second one, over
the same socket: `second-screen-acquire` (with a `reason`, a short name for the
log), `second-screen-release` and `second-screen-status`. Any answer to the
first but `second-screen-acquired` means the program keeps to one screen; an
`error` says why in `code` (`one-screen`, `busy`, `full`, `not-yours`,
`invalid`), and a Leaf that doesn't know the request answers `unknown type`.

While a program holds the second screen, Leaf lights the panel and leaves it
alone. The holder is the process that asked, known from Unix peer credentials,
so there is no token. The hold ends when the process does. Jawaka forgets the
holders when it restarts itself, and asking again is always fine. The program
in front goes before a companion that lives on beside it: the companion has
the panel again when the other gives it back.

A script asks for its own process and then runs the program with `exec`:

```sh
if "$UMRK_LAUNCHER_PATH/bin/jawaka-platformctl" second-screen acquire \
    --pid $$ --reason "My emulator" >/dev/null; then
    export SDL_VIDEO_WAYLAND_WMCLASS=two-screens
fi
exec ./my-emulator
```

Which panel a window goes to is xylem's part, by the window's app id:
`two-screens` for a program with a window on each panel (each window goes to
the output it asks to be fullscreen on, so the main one has to ask for the top
panel), and `two-screens-bottom` for a companion on the bottom panel, which
never takes the buttons.

A Nintendo DS game in a standalone emulator still has both screens without
asking. Use `make second-screen-daemon-test` for coverage.

### Library relocation reservations

The daemon advertises `relocate-games-v1` in `hello-ok.features`. A mover first
sends the complete stable-identity batch to `library-relocate-prepare`, then
uses `status`, `commit`, `revert`, `abort`, and `finish` operations. Prepared,
committed, and reverted batches persist in Primary-owned SQLite. During that
reservation, scans suppress only the batch's exact old/new keys and launches
of the affected game ids fail with `game is relocating`.

Commit and revert preserve `games.id` and bump `library.generation` exactly
once inside the mapping transaction. `finish` releases the reservation and
returns `scan_ticket_generation`; the operation becomes `finished` only after
a successful reconciliation scan publishes a generation greater than the
current commit/revert mapping generation.

`jawaka-platformctl` provides typed commands:

```sh
jawaka-platformctl capabilities
jawaka-platformctl relocate-prepare OP GENERATION ITEMS_JSON
jawaka-platformctl relocate-status OP
jawaka-platformctl relocate-commit OP
jawaka-platformctl relocate-revert OP
jawaka-platformctl relocate-abort OP
jawaka-platformctl relocate-finish OP
```

The client uses the full 16 MiB framed transport, strictly parses daemon JSON,
and exits nonzero for daemon errors or unexpected state/generation replies.
Socket resolution is `UMRK_DAEMON_SOCKET`, then `JAWAKA_SOCKET_PATH`, then the
runtime-derived default. Use
`make relocation-test relocation-ipc-smoke` for transaction and native IPC
coverage.

The MLP1 launcher payload also installs `jawaka-inhibitctl`. PortMaster uses
its `hold` command for the full lifetime of a journaled cross-card package
move, so an automatic or explicit suspend cannot interrupt an active copy or
publication phase.

### Xylem app packages in Pak Rat

On xylem, an app's package or `pak.json` may name `<board>-xylem` as its
platform as well as `<board>`. Such a package is for xylem only: Leaf 0.14 on
stock LoongOS matches the board's own id exactly, so it never lists, installs
or shows it. It
still installs to `Apps/<board>/`, and an `apps[]` package for `<board>-xylem`
needs the same ungated safe floor as any other. When an app has packages for
both `<board>` and `<board>-xylem`, xylem takes the `-xylem` one only.

Apps that need stock LoongOS (the stock PortMaster manager, Video From Hell)
are not listed or installed on xylem, and the library hides a copy already on
the card: by its `pak.json` `id`, the store id Pak Rat installed it under, or,
for the stock PortMaster, its name with a plain `<board>` platform. That is about
stock's packages: a `<board>-xylem` package of the same app is listed and shown
like any other.

### Package replacement barrier

The daemon advertises `package-quiesce-v1` for PKG-1 callers: tools that
replace a package's files while the launcher runs. A caller sends
`package-quiesce-begin` with a bounded `operation_id`; Jawaka snapshots every
service, blocks new service generations and foreground app launches, and does
not reply `ok` until every owned process group is verified absent. Stale or
unverified generations fail closed before the caller may change package bytes.

After replacement, the caller sends `package-quiesce-end` with the same id.
Jawaka rescans manifests while the start latch is still held, restores the
snapshotted persistent enablement, and starts only desired-enabled services.
Session-only Run state is intentionally not restored.

Raw diagnostic calls are available through `jawaka-platformctl`:

```sh
jawaka-platformctl request \
  '{"type":"package-quiesce-begin","operation_id":"manual-check"}'
jawaka-platformctl request \
  '{"type":"package-quiesce-end","operation_id":"manual-check"}'
```

## Repo Notes

- `scripts/mockgen.sh` creates the local mock SD-card tree.
- `third_party/cjson/` is vendored and used by the IPC/config paths.
- `third_party/catastrophe/` is still a placeholder; use `CATASTROPHE_DIR` or an
  adjacent `../Catastrophe` checkout.
- Current planning documents live in the sibling workspace repo under
  `umrk-workspace/plans/Jawaka/`.
- `docs/PLAN.md` and `docs/ARCHITECTURE_DECISIONS.md` are historical planning
  docs. Current behavior is best reflected by this README, the Makefile, and
  the implementation under `cmd/` and `internal/`.

## License

Jawaka is released under the MIT License. See `LICENSE`.
