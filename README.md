<p align="center"><img src="assets/logo.png" width="680" alt="StarCraft 64 PS2"></p>

# StarCraft 64 for PlayStation 2

**Native PS2 port by [Santolege](https://github.com/Santolege) · v0.4.0 · Stage 4 preview**

[Download the installer ZIP](https://github.com/Santolege/StarCraft64PS2/releases/download/v0.4.0/StarCraft64PS2-v0.4.0.zip) · [Release notes](https://github.com/Santolege/StarCraft64PS2/releases/tag/v0.4.0) · [Русский](docs/RU.md) · [Українська](docs/UK.md) · [Build from source](docs/BUILD.md)

The port recompiles the Nintendo 64 game code for the PlayStation 2 Emotion Engine. The Graphics Synthesizer draws the map, units and interface. The resulting disc image boots directly in PCSX2 without a separate N64 emulator.

**Bring your own US cartridge dump.** The download contains a BPS patch and an offline installer. No ROM, prebuilt game ISO, BIOS or soundtrack is included. This unofficial preview has been tested in PCSX2. Physical PS2 compatibility is unverified.

| Main menu | Terran briefing | Wasteland |
|:---:|:---:|:---:|
| [![Menu](assets/menu.png)](assets/menu.png) | [![Briefing](assets/briefing.png)](assets/briefing.png) | [![Wasteland](assets/wasteland.png)](assets/wasteland.png) |

*PCSX2 captures from a development build. Click a frame for the original image.*

## New in Stage 4

Hold **Select** and click **R3** or **L3** to open **PlayStation 2 Options**. Start with **Original**, NTSC 480i and 4:3. For the first mission, try Enhanced for smoother fog or Performance to reduce video memory use. [Compare the three presets](docs/TESTING.md).

| Options page | What to change |
|---|---|
| Graphics | Original, Enhanced or Performance, texture filtering, fog and PS2 overlay scale |
| Display | Video mode, aspect ratio, safe area, offsets, brightness and flicker filter. 16:9 Safe keeps the 4:3 picture. |
| Controls | Standard, Swap A/B or RTS-R2, cursor response and vibration |
| Audio | Master volume and stereo or mono output |
| Memory Card | Save PS2 options to memory card or reload them. Settings live in mc0:/STARCRAFT64/sc64_ps2.cfg, separate from game progress. |

**Lost the picture?** Wait 10 seconds for rollback. Cross confirms a new mode and Circle cancels it. Hold **L1 + R1 + Select** at boot to restore NTSC 480i in 4:3.

**Upgrading from v0.3.0?** Back up the whole STARCRAFT64 save folder. Extract the new ZIP into a fresh directory and patch your original ROM again. Keep the previous ISO until you have checked your saves.

## First launch

1. Download **StarCraft64PS2-v0.4.0.zip** from [Releases](https://github.com/Santolege/StarCraft64PS2/releases/tag/v0.4.0). Extract the entire archive to a writable folder. GitHub's automatic source archives do not contain the patch.
2. Place your unmodified NTSC-U big-endian dump beside `apply_patch.py` and name it `starcraft64.z64`. The installer checks the file contents. Renaming a byte-swapped dump will not convert it.
3. With Python 3.9 or newer installed, double-click **Build ISO.cmd** on Windows. On Linux or macOS run `python3 apply_patch.py` in that folder. No additional packages are required.
4. Open **StarCraft64_PS2.iso** in PCSX2 with your own PS2 BIOS and a formatted virtual memory card in slot 1. Start with stock speed settings and a 4:3 display.
5. Choose **Single Player · Episode I · 1. Wasteland**. Press Start on the location screen, then Cross to page through the briefing and begin the mission.

The installer never overwrites an existing ISO. For custom paths use `python apply_patch.py "path/to/game.z64" "path/to/new.iso"`. An alternative BPS patcher should be given the ROM as source and a new **.iso** file as output.

| Verification | Expected value |
|---|---|
| Source | 33,554,432 bytes · USA · big-endian |
| ROM SHA-256 | `e7d21880c13953b45b8f8db6b2b6cfa02daa29d35b23799a967e96f21001b020` |
| Patched ISO SHA-256 | `c1d9c4b0a16e79276015d56377b729f84b40e76de5f59c17a9ac1e298c21acfb` |

## DualShock 2

| Standard preset | Game action or N64 equivalent |
|---|---|
| Left stick | Move cursor and navigate |
| Cross | A · select, confirm, hold and drag a selection box |
| Circle | B · contextual order or back |
| Start | Start or pause |
| L2 / R2 | Z |
| L1 / R1 | L / R |
| Right stick | Directional C buttons |
| Square / Triangle | C-left / C-up |
| D-pad | Directional pad |
| Select + R3 or Select + L3 | Open the PS2 options menu |

Adjust sensitivity, deadzone, acceleration, axis inversion, vibration and button presets in the PS2 menu. Choose **STANDARD** to match the table. Some original prompts still use N64 labels.

## Saves and recovery

Use a formatted card with free space. The primary location is `mc0:/STARCRAFT64/`, followed by slot 2 and USB fallback. The port stores FlashRAM in `sc64.fla` with a CRC file and a previous-save backup. Keep a copy of the entire directory before upgrading. Let writes finish before removing media. A PCSX2 save state is separate from a memory-card save.

## What has been tested?

- **PCSX2** · intro, menu navigation, briefing, Wasteland, cursor movement, unit selection and movement orders. The automated controller test delivered 100 of 100 short presses.
- **Cold boot** · the saved 128 KiB FlashRAM file reloaded with matching CRC after restarting PCSX2. Campaign completion and mission unlocks remain unverified.
- **Heavy combat** · large battles can slow down significantly. The Stage 3 synthetic 200-unit stress test reached about 5.3 display lists per second. See [measurements and limitations](docs/TESTING.md).
- **Still open** · physical consoles, full campaigns, long sessions, multiplayer and USB input. The game is in English.

[Report a bug](https://github.com/Santolege/StarCraft64PS2/issues/new/choose) with the exact scene, settings and steps. Do not attach ROMs, ISOs, BIOS images or other game files.

## Credits

PS2 port and release by **Santolege**. Based on [n0madic/StarCraft64-recomp](https://github.com/n0madic/StarCraft64-recomp), [N64Recomp](https://github.com/N64Recomp/N64Recomp), N64ModernRuntime, [PS2SDK](https://github.com/ps2dev/ps2sdk) and [gsKit](https://github.com/ps2dev/gsKit). See [component notices](notices/README.md).

StarCraft and its original assets belong to their respective rights holders. This independent fan project is not affiliated with or endorsed by Blizzard Entertainment, Nintendo or Sony.
