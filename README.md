# SkyPrecisionFix (Skyrim SE 1.5.97 + AE 1.6.x)

An SKSE64 plugin for **Skyrim Special Edition 1.5.97** and **Anniversary Edition 1.6.x** (including Steam 1.6.1170 and GOG 1.6.1179) that eliminates the discrete stuttering / jumping movement of stars and moons on long-running save files (particularly noticeable past **512+ in-game days**).

## Root Cause

In `RE::Calendar::Update`, Skyrim tracks intra-day time in `GameHour` (`[0, 24)`, with `~0.0069` in-game-second resolution) and integer days in `Calendar::rawDaysPassed`, then packs both into a single **32-bit IEEE 754 `float`** global:

```cpp
gameDaysPassed->value = rawDaysPassed + (gameHour->value / 24.0f);
```

Once `GameDaysPassed` crosses `512` (`2^9`) days, its 32-bit float step size (ULP) reaches `2^-14` days = **`5.2734` in-game seconds** (`0.264` real-world seconds at default `TimeScale = 20`, or ~`3.79` discrete jumps per second):

1. **Star Rotation (`RE::Stars::Update`):** Because Skyrim rotates the star dome over a sidereal period (`fStarsRotateDays = 1.002700`), `RE::Stars::Update` reads `GameDaysPassed` rather than `GameHour`. At `512+` days, the star dome freezes for dozens of frames at a time and snaps in `~0.022°` jumps.
2. **Moons & Night Shadows (`po3_MoonMod.dll` / `EVLaS`):** *Moons and Stars - Sky Overhaul SKSE* (`po3_MoonMod.dll`) reads the already-quantized 32-bit `Calendar::GetDaysPassed()` float before promoting to `double` in `Hooks::Position::set_moon_angle`, causing Masser, Secunda, and `EVLaS` moon-locked night shadows to step at the same `~3.8 Hz` rate.

## How SkyPrecisionFix Works

* **Never mutates `GameDaysPassed`:** Quests, Papyrus threads, survival mods, and *Seasons of Skyrim* continue reading the untouched `GameDaysPassed` global (`521+`, etc.).
* **64-bit `double` Time Reconstruction:** Reconstructs exact elapsed days each frame from `Calendar::rawDaysPassed + double(GameHour) / 24.0` (with automatic `round(GameDaysPassed - GameHour/24)` fallback if `GameDaysPassed` was modified via console), restoring sub-millisecond (`~2,900 Hz`) smoothness even after `100,000+` in-game days.
* **`RE::Stars::Update` Fix:** Hooks `VTABLE_Stars[3]` and redirects only `Stars::Update`'s `Calendar` pointer read to a private snapshot whose sidereal phase is reduced modulo live `fStarsRotateDays` in `double` precision, preserving exact constellation positions, rotation axes (`MoonsAndStars.esp`), and vanilla sunrise/sunset alpha fading.
* **`po3_MoonMod.dll` Fix:** On `kPostPostLoad`, upgrades `po3_MoonMod.dll`'s `set_moon_angle` time load in-place to use full 64-bit `double` elapsed days (with an automatic Xbyak stub fallback supporting both `v2.0.2` and `v2.1.0+` `po3_MoonMod.ini` formats).

## Requirements

* Skyrim Special Edition **1.5.97.0** or Anniversary Edition **1.6.x** (Steam 1.6.1170, GOG 1.6.1179)
* [SKSE64](https://skse.silverlock.org/) for your game version (2.0.20 for 1.5.97, 2.2.6 for 1.6.1170, GOG build for 1.6.1179)
* [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444) (`version-1-5-97-0.bin` on SE, `versionlib-1-6-*.bin` on AE)

## AE Support

The same DLL runs on SE and AE; it picks the Address Library IDs for the running game at load:

| Address | SE 1.5.97 ID | AE 1.6.x ID |
| --- | --- | --- |
| `VTABLE_Stars` | 243012 | 196521 |
| `Stars::Update` | 25788 | 26342 |
| Function after `Stars::Update` (scan bound) | 25789 | 26343 |
| `Moon::Update` | 25626 | 26169 |
| `Calendar` singleton | 514287 | 400447 |
| `fStarsRotateDays` value | 502601 | 370220 |
| po3_MoonMod hook site in `Moon::Update` | +0x121 | +0x146 |

* The AE IDs were checked against GOG `SkyrimSE.exe` 1.6.1179 with `tools/ae_analysis.py`: `Stars::Update` is 0x550 bytes and holds one `Calendar` read (+0x441), and `fStarsRotateDays` is identified by its setting name.
* *Moons and Stars* 2.1.0.1 (the AE build of `po3_MoonMod.dll`) compiles the `GetDaysPassed()` read with its `1.0f` fallback moved out of line, so the contiguous 1.5.97 pattern does not exist there. `PatchPo3MoonModBufferSplit` matches that layout and patches it in place; the unit tests run the patched bytes live.
* AE SKSE never calls `SKSEPlugin_Query`, so the plugin also exports `SKSEPlugin_Version` (Address Library, post-1.6.629 structs) and repeats the runtime check in `SKSEPlugin_Load`.

## Installation (Vortex / MO2)

Install `dist\SkyPrecisionFix-1.1.0-SE-AE.zip` directly via Vortex ("Install From File") or Mod Organizer 2. No `.esp` plugin is required and it is safe to install or uninstall mid-save.

Logs are written to:
`Documents\My Games\Skyrim Special Edition\SKSE\SkyPrecisionFix.log`

## Building

From PowerShell (uses `Enable-MSVC` from your PowerShell profile if available, or auto-detects Visual Studio Build Tools):

```powershell
.\build.ps1
```

## License

This project is licensed under the [MIT License](LICENSE).

