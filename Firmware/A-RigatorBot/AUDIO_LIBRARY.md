# A-Rigator DFPlayer audio library

All audio files must be stored directly in the microSD card root. Do not create subfolders.

## Protected robot sound effects

These filenames are reserved and must never be repurposed as music.

| Root file | Sound effect | Intended trigger |
|---|---|---|
| 0001.mp3 | Startup / power-on | Firmware startup |
| 0002.mp3 | Robot ready | Startup readiness announcement |
| 0003.mp3 | Shutdown / power-off | Factory reset / restart shutdown cue |
| 0004.mp3 | App connected | BLE or MQTT app connection |
| 0005.mp3 | App disconnected | BLE or MQTT app disconnection |
| 0006.mp3 | Irrigation starting | Irrigation sequence begins |
| 0007.mp3 | Water spraying ambience | Pump transitions from OFF to ON |
| 0008.mp3 | Irrigation completed | Irrigation sequence completes |
| 0009.mp3 | Irrigation paused | Reserved until an explicit pause command/state is implemented |
| 0010.mp3 | Irrigation resumed | Reserved until an explicit resume command/state is implemented |
| 0011.mp3 | Autonomous mode activated | Autonomous mode starts |
| 0012.mp3 | Autonomous mode stopped | Autonomous mode stops |
| 0013.mp3 | Obstacle detected | Obstacle enters stop range |
| 0014.mp3 | Obstacle cleared | Previously detected obstacle clears |
| 0015.mp3 | Navigation complete | Pathway mode is ended |
| 0016.mp3 | Low water | Valid tank reading reaches 20% or less |
| 0017.mp3 | Low battery | Battery reaches configured low/critical threshold |
| 0018.mp3 | System error | Motor-shield recovery failure |
| 0019.mp3 | Emergency stop | Emergency stop is latched |
| 0020.mp3 | Cute alligator growl | Random idle / personality sound |
| 0021.mp3 | Happy electronic chirp | Tank level recovers to 25% or more |
| 0022.mp3 | Funny confirmation | Party Mode No Music / stop-playback confirmation |
| 0023.mp3 | Victory jingle | Delayed sting after irrigation completes |

## User-selectable music

Music files also live in the root directory, beginning at 0024.mp3. App command IDs remain 1-10 and are translated by firmware to root indexes 24-33.

| App music ID | Root file | Display title |
|---:|---|---|
| 1 | 0024.mp3 | Title to be supplied (example: 24K Magic) |
| 2 | 0025.mp3 | Title to be supplied |
| 3 | 0026.mp3 | Title to be supplied |
| 4 | 0027.mp3 | Title to be supplied |
| 5 | 0028.mp3 | Title to be supplied |
| 6 | 0029.mp3 | Title to be supplied |
| 7 | 0030.mp3 | Title to be supplied |
| 8 | 0031.mp3 | Title to be supplied |
| 9 | 0032.mp3 | Title to be supplied |
| 10 | 0033.mp3 | Title to be supplied |

App ID 0 means No Music / stop playback. Add future songs after 0033.mp3 without renumbering the sound effects.

## DFPlayer handling notes

- Keep all files in the SD card root.
- Keep four-digit zero-padded filenames (0001.mp3, 0024.mp3, etc.).
- Copy files in ascending numeric order and verify the DFPlayer's index order after reformatting or replacing the card.
- Firmware uses DFPlayer root playback indexes; validate that index 24 actually plays 0024.mp3 on the physical card before demo day.
