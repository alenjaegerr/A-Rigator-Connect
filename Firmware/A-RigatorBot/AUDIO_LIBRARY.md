# A-Rigator Audio Library

All audio files are stored in the DFPlayer Mini microSD card root directory. Use four-digit, zero-padded MP3 filenames.

## Robot sounds

| Root filename | Sound | Firmware use |
|---|---|---|
| 0001.mp3 | Startup | Played explicitly at boot |
| 0002.mp3 | Reserved | No automatic ready announcement |
| 0003.mp3 | Shutdown | Factory reset / restart shutdown cue |
| 0004.mp3 | App connected | BLE or MQTT app connection |
| 0005.mp3 | App disconnected | BLE or MQTT app disconnection |
| 0006.mp3 | Irrigation starting | Irrigation sequence begins |
| 0007.mp3 | Water spraying ambience | Pump transitions from OFF to ON |
| 0008.mp3 | Reserved | Idle/personality playback removed |
| 0009.mp3 | Reserved | Idle/personality playback removed |
| 0010.mp3 | Reserved | Idle/personality playback removed |
| 0011.mp3 | Irrigation completed | Irrigation sequence completes |
| 0012.mp3 | Autonomous start | Autonomous operation begins |
| 0013.mp3 | Autonomous stop | Autonomous operation stops |
| 0014.mp3 | Obstacle detected | Obstacle alert |
| 0015.mp3 | Obstacle cleared | Obstacle no longer detected |
| 0016.mp3 | Navigation complete | Pathway mode completes/stops |
| 0017.mp3 | Water low | Tank level reaches low threshold |
| 0018.mp3 | Battery low / critical | Battery warning |
| 0019.mp3 | System error | Motor-shield recovery failure |
| 0020.mp3 | Emergency stop | Emergency stop is latched |
| 0021.mp3 | Funny confirmation | Explicit funny confirmation event only; not used by No Music / Stop Party |
| 0022.mp3 | Reserved | Available for a future robot sound |
| 0023.mp3 | Victory jingle | Delayed sting after irrigation completes |

## User music library

Music begins at **0024.mp3**. App command IDs remain 1-10 and are translated by firmware to root indexes 24-33.

| App track ID | Root filename | Display title | Original supplied filename |
|---:|---|---|---|
| 1 | 0024.mp3 | 24K Magic — Bruno Mars | 24K Magic (extension/name not specified) |
| 2 | 0025.mp3 | Waltz No. 2 — Dmitri Shostakovich | Dmitri Shostakovich - Waltz No. 2.mp3 |
| 3 | 0026.mp3 | Waltz of the Flowers — Tchaikovsky | Tchaikovsky - Waltz of The Flowers.mp3 |
| 4 | 0027.mp3 | Baby Shark Dance — PINKFONG | Baby Shark Dance #babyshark Most Viewed Video Animal Songs PINKFONG Songs for Children.mp3 |
| 5 | 0028.mp3 | Raining in Manila — Lola Amour | Lola Amour - Raining in Manila (Official Lyric Video).mp3 |
| 6 | 0029.mp3 | Magtanim Ay Di Biro — Filipino Folk Song | Magtanim Ay Di Biro Filipino Folk Song robie317.mp3 |
| 7 | 0030.mp3 | Basang-Basa Sa Ulan — Aegis | Aegis - Basang-Basa Sa Ulan (Lyrics).mp3 |
| 8 | 0031.mp3 | Zen Garden Ambience — 30 Minutes | 30 Min Zen Garden Ambience Bamboo Flute, Koto & Nature Sounds ASMR.mp3 |
| 9 | 0032.mp3 | Nighttime in a Philippine Rural Town | Night Ambient Sounds – Nighttime in a Philippine Rural Town [RAW AUDIO].mp3 |
| 10 | 0033.mp3 | It Will Rain — Bruno Mars | Bruno Mars - It Will Rain (Lyrics).mp3 |

App ID 0 means No Music / stop playback and is intentionally silent; it does not trigger 0021.mp3. BLE and MQTT music commands are acknowledged with the robot-confirmed app track ID and root filename, and telemetry reports the same selected track so the app can resynchronize after reconnecting. Rename each supplied song file to its assigned four-digit root filename in the table. The first entry was supplied as “24k magic” without an exact source filename; use 0024.mp3 for that song. Add future songs after 0033.mp3 without renumbering the sound effects.

## microSD preparation and validation

- Keep all 33 files in the microSD card root directory, not inside a folder.
- Keep four-digit zero-padded filenames (0001.mp3, 0024.mp3, etc.).
- Copy the files in ascending filename order where practical.
- On power-up, the firmware stops any DFPlayer auto-resume playback after initialization, then explicitly plays root file 0001.mp3 as the startup cue.
- Verify that DFPlayer root playback index 1 plays 0001.mp3, index 8-10 remain reserved and are not automatically played, index 23 plays 0023.mp3 (victory jingle), and index 24 plays 0024.mp3 (24K Magic).
- Idle/personality audio and the delayed ready cue are disabled. The audio playback path no longer applies idle/music ownership gates or announcement-priority suppression.
- The app treats a track as confirmed only after the robot acknowledges the matching app track ID and root file number. Track 0 confirms a silent stop.
- The shared autonomous audio control sets the robot's 0-30 volume over BLE or MQTT.
