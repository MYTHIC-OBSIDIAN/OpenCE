# OpenCE Achievements

The companion program of the campaign's achievements
(`port/linux/game/achievements.c`): a Windows tray program that shows an
"Achievement unlocked" pop-up, with a sound, as the game earns each one, and
the list of all 37 (780 points) when it is opened.

The game keeps achievements per profile: each is written once to the
`achievements.log` of the profile that earned it, in the profile's folder
under its save root's `u` folder (`savegame\u\` next to `halo.exe`,
`paths.saves`, or `%APPDATA%\halo\u\`), 16 bytes a record: the achievement's
number (`Data.cs`), 0, and a Windows FILETIME. `achievements_profile.txt` in
the `u` folder names player 1's profile (UTF-8), then each local player's log
from the `u` folder, player 1's first, as they change. The list is player 1's
profile's, titled with its name, and follows player 1 to another profile;
pop-ups come for any local player's. Before the game has written that file
(an older build) the list is the one `u\achievements.log`, titled
"Achievements". A `Gamerpic.png` next to the program is the picture in the
list's header.

The game itself also reports each profile's achievements in plain text,
without the program: `%LOCALAPPDATA%\Halo Waypoint\<gamertag>-Halo Combat Evolved.txt`, a
line for each (NAME - LOCKED/UNLOCKED - GAMERSCORE - DESCRIPTION - UNLOCK
DATE/TIME), written as the game opens and closes and as one is unlocked
(the port's README, "Achievements").

The list works with the mouse, the keyboard and an Xbox controller: up and
down (arrow keys, D-pad, left stick) move the selection, Page Up / Page Down
and the triggers a page, left and right (arrow keys, D-pad) or Y the order
(ALL, BY DATE, BY GAMERSCORE), Tab and the bumpers the filter (SHOW ALL, UNLOCKED, LOCKED),
X (or the small arrows on the header's picture) the picture, and Escape, B
or Back close it. `scroll.wav` plays as the list scrolls or the selection moves,
`filter.wav` as the order, the filter or the picture changes, and
`window.wav` once as the window opens or closes.

With `game.achievements_app` on (the default), the game starts
`Achievements.exe --background` when it is next to `halo.exe`; it closes
itself after the game. Started without `--background` (or from its tray
icon) it shows the list.

## Building

`Build.bat` builds it with the C# compiler that ships with Windows (.NET
Framework 4) and puts `Achievements.exe` next to `halo.exe` when that is this
folder or up to three folders above it.

The pictures and the sound are not in the repository. Put them in an
`assets` folder here before building; every one is optional, and a missing
one is drawn plainly:

| File | What |
| --- | --- |
| `assets\icons\<number>.png` | Each achievement's picture, by its number in `Data.cs` (1 to 37), with a transparent background (`tools\achievements\clear_icons.py` takes the 360 icons' black off) |
| `assets\toast.png`, `assets\toast_globe.png` | The pop-up's bar |
| `assets\gscore.png` | The points symbol |
| `assets\win_minimize.png`, `assets\win_close.png` | The list window's minimise and close buttons, the Halo PC installer's: 24x24 tiles, six states one under another (24x144; normal, hover and pressed are the first three). Without them the same slanted tiles are drawn |
| `assets\achievement.mp3` | The pop-up's sound |
| `assets\header.png` | The header's background: as wide as the header, a band near its foot shown |
| `assets\gamerpic_0.png`, `gamerpic_1.png`, ... | The square pictures in the header to choose from (the first, the Halo logo, is the default), in order, up to the first number missing. The small arrows on the picture's sides, or X on the controller, cycle them; the choice is each profile's, kept in `achievements_gamerpic.txt` beside its `achievements.log` |
| `assets\tile.png` | The square picture in the header, when there are no `gamerpic_N.png` and no `Gamerpic.png` |
| `assets\scroll.wav`, `assets\filter.wav`, `assets\window.wav` | The list's sounds (WAV), Games for Windows - LIVE's `btn_Focus`, `btn_Select` and `tab_Switch`; files of those names next to the program win |
| `assets\cursor.cur` | The list window's cursor (else `cursor.cur` here: the game's menu cursor) |
| `assets\app.ico` | The program's icon (else `port\windows\opence-icon.ico`) |

Pictures named after an achievement in an `Achievement Icons` folder next to
the program or the game are used in place of the built-in ones.
