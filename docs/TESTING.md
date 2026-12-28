# Stage 3 test record

These figures are from the project's PCSX2 logs. They measure display-list throughput and do not establish the number of distinct images visible per second. They are not physical console measurements.

| Test | Result |
|---|---|
| Main menu | 25.22 DL/s |
| Active Wasteland | 29.17 DL/s |
| Controller input | 25 of 25 at each of 50, 100, 150 and 250 ms |
| Audio buffer | No underruns or overruns reported in the campaign sample |
| Save and reboot | 128 KiB FlashRAM reloaded on slot 1 with matching CRC32 609BEC9F |
| Intro | Post-optimization FMV regression passed |

## Combat stress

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
