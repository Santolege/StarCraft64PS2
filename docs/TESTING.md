# Stage 4 test record

PCSX2, NTSC 480i, 4:3. DL/s counts game display lists per second. It cannot tell you how many unique frames reached the screen. The emulator can report 60 VPS while the game updates less often.

| Preset | Buffer | Menu DL/s | Wasteland DL/s | Short presses received | Audio underruns / overruns |
|---|---|---:|---:|---:|---:|
| Original | 640×448 | 24.34 | 28.75 | 100/100 | 0 / 0 |
| Enhanced | 640×448 | 24.11 | 28.04 | 100/100 | 0 / 0 |
| Performance | 512×448 | 24.24 | 28.83 | 100/100 | 0 / 0 |

Performance saves 448 KiB of VRAM. Its small lead in Wasteland does not establish a general speedup. The intro timing check recorded a playback ratio of 1.0001 and final drift of 9.11 ms.

## Check options after upgrading

1. Start with NTSC 480i and 4:3. Hold Select and click R3. Change one graphics setting and save it under Memory Card.
2. Restart without a save state. Reopen the menu and compare the stored value.
3. Test a display change only on compatible equipment. Let the 10-second confirmation expire and verify restoration of the previous picture.
4. Report the preset and scene alongside any performance issue. The measurements above do not cover 480p, PAL 576i, widescreen or real hardware.

## Historical results from Stage 3


These figures are from the project's PCSX2 logs. They measure display-list throughput and do not establish the number of distinct images visible per second. They are not physical console measurements.

| Test | Result |
|---|---|
| Main menu | 25.22 DL/s |
| Active Wasteland | 29.17 DL/s |
| Controller input | 25 of 25 at each of 50, 100, 150 and 250 ms |
| Audio buffer | No underruns or overruns reported in the campaign sample |
| Save and reboot | 128 KiB FlashRAM reloaded on slot 1 with matching CRC32 609BEC9F |
| Intro | Post-optimization FMV regression passed |

### Combat stress (Stage 3 only)

These are synthetic workloads. The count is the test setting, not the total number of entities on the map.

| Requested units | DL/s |
|---:|---:|
| 25 | 16.76 |
| 50 | 14.88 |
| 100 | 9.35 |
| 150 | 7.26 |
| 200 | 5.29 |

Large battles remain the main performance limitation. A successful boot or a stable emulator refresh rate does not imply a smooth battle.

## Reproduce a short play test

1. Record the release tag, emulator version, renderer, internal resolution and speed settings. Use a separate formatted test card.
2. Open Single Player, choose Episode I and select Wasteland. Confirm that the briefing text and portraits render.
3. Dismiss the advisor. Select a marine with Cross, move the cursor and issue a Circle order. Check that the unit moves and the minimap updates.
4. Check a camera pan, selection box and short button taps. Report lost input separately from visual stutter.
5. For storage tests, quit fully and start again without a save state. Report the card slot and whether progress persisted.

Full campaign completion, mission-unlock persistence, extended soak tests, network play, hardware USB input and real PS2 testing remain open.
