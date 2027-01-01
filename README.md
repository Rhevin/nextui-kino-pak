# Kino – video player for NextUI

Plays films and series from the SD card (`Videos/`) or a [Jellyfin](https://jellyfin.org) server on your home network. Supports the TrimUI Brick, TrimUI Smart Pro (`tg5040`) and Anbernic RGxx H700 handhelds (`h700`). Drawn with [Dot](https://github.com/evolver79/nextui-dotui).

> **This is a fork** of [evolver79/nextui-kino-pak](https://github.com/evolver79/nextui-kino-pak) that adds H.264 and HEVC hardware decoding on the Anbernic H700 (made for the RG SP on BaseOS) and updates the bundled libraries. For everything else, use the original.
>
> There are no ready-made paks here: the H700 build needs Allwinner's CedarC libraries, which are partly closed and have no clear licence to pass on. `./package.sh` fetches them from a pinned commit and builds a pak for your own device.

<p>
<img src="docs/screens/browse-series.png" width="49%" alt="Browsing a series">
<img src="docs/screens/local-grid.png" width="49%" alt="Cover grid">
<img src="docs/screens/playing.png" width="49%" alt="Playing with controls and subtitles">
<img src="docs/screens/options.png" width="49%" alt="Options">
<img src="docs/screens/library-covers.png" width="49%" alt="Videos as covers">
<img src="docs/screens/library-list.png" width="49%" alt="Videos as a list">
</p>

## Features

- **SD card & cover grid:** browse folders and videos with thumbnails, runtime, codec and resume progress. Film folders display as a cover grid using local artwork (`Film.jpg`, `poster.jpg`, etc.) or extracted frames. Folders named `Title (2024)` show their year, and folders show the size and codec of their first video.
- **Library view:** the Library tab in Options shows films and series as a list with an info card instead of covers, on the SD card and in Jellyfin.
- **Covers from Jellyfin:** `tools/jellyfin-covers.py`, run on a computer, names the shows on the SD card as Jellyfin does and adds the covers of shows and seasons. Resume positions are kept.
- **Jellyfin:** auto-discovers your server (or asks for its address when it can't find it) and signs in with Quick Connect. Supports Continue watching, Next up, cover grids, direct play or automatic transcoding, progress sync, Up next countdown, and Skip intro/recap/credits.
- **Downloads:** press **R2** on a film or episode in Jellyfin to keep it on the SD card, in `Videos/Downloads`, with its cover and subtitles. It plays without Wi-Fi, and a download that breaks off goes on where it was. Kino has to be open; downloads wait while a film streams. What's still coming in is at the top of the Downloads folder. With ◀ ▶ you choose between **Original**, the file as it is, and **Small**: the server converts it to at most 720p, under 1 GB an hour. Films Kino can't play as they are (10-bit, HDR, 4K) come as Small.
- **Scrubbing & battery:** press **▼** while playing to scrub, with a picture of where you'll land (decoded from the film, or Jellyfin's trickplay images when the server has them; up to 1080p). The controls also tell you what time the film will be over (if the handheld's clock is set) and how much battery is left.
- **Audio & subtitles:** choose preferred audio and subtitle languages in Options, or press **▲** while playing to switch tracks on the fly. Renders embedded, external (`.srt`/`.ass`) and Jellyfin subtitles in Noto Sans across four sizes.
- **Speaker sound:** Options → Audio: `Movie` or `Anime` make voices clearer and even out quiet and loud scenes on a small speaker. `Balanced` leaves the sound alone. On the H700, headphones, Bluetooth and USB sound are always left alone, and Kino says when the sound moves between them and the speaker.
- **Wi-Fi sign:** next to the item count in the lists while connected, with dim outer arcs when the signal is weak.
- **Picture controls:** picture filters (sharpen, warm, cool, black & white, retro CRT), aspect modes (including automatic black-bar cropping), film brightness, contrast and deinterlacing.
- **Night dim:** makes the screen darker than its lowest brightness, in three steps (**START**, or Options → Device).
- **Recently played:** the last 3 films and episodes you played from `Videos`, in a list of their own under Jellyfin. The Library tab in Options changes how many (up to 10), or turns it off.
- **Sleep when idle** (H700): a paused film or a menu left alone for 30 seconds, 1 minute (the default) or 1.5 minutes puts the handheld to sleep, not while it charges, downloads or is on HDMI. The power button wakes it where it was, a film still paused. Options → Device changes the time, or turns it off.
- **Hidden files:** the Library tab in Options can list files and folders whose names start with a dot.
- **Performance:** Allwinner CedarC hardware decoding (H.264 / 8-bit HEVC up to 1080p) on TrimUI (`tg5040`); on H700 (`h700`) H.264 and 8-bit or 10-bit HEVC. Adapts automatically to `1024×768`, `1280×720`, `640×480`, `720×480` and `720×720` screens.

## H700 benchmark

Anbernic RG SP, BaseOS 1.7.2 with NextUI, test clips at 24 fps, one run each with `kino --bench` (10 seconds; 7 from h700.3 on). CPU: 100% = one core.

| Clip | Decoder | CPU, v1.3.1-h700.1 | CPU, v1.3.1-h700.2 | CPU, v1.3.1-h700.3 | CPU, now |
|---|---|---|---|---|---|
| 480p H.264 | hardware | 98% | 23% | 12% | 9% |
| 480p H.264, subtitles on | hardware | not measured | 42% | 14% | 11% |
| 1080p H.264 | hardware | 120%, dropping frames | 25% | 12% | not measured |
| 720p HEVC | hardware (h700.1: software) | 167%, dropping frames | 33% | 12% | 10% |
| 1080p HEVC | hardware (h700.1: software) | not measured | 26% | 12% | 10% |
| 1080p HEVC 10-bit | hardware (h700.1: software) | not measured | 26% | 12% | 10% |

The HEVC numbers under "now" are from 12-second runs. More on HEVC, against software and what plays: [docs/HEVC.md](docs/HEVC.md).

What changed:

- Sound goes straight to ALSA. SDL woke the CPU 945 times a second to ask the sound card whether there was room; ALSA about 25 times.
- The GPU reads the decoded picture where the video engine left it (a dma-buf, `src/gpu.c`); before, the CPU copied every frame three times. Subtitles are a layer of their own, sent to the GPU only when they change, and have an outline instead of a black box. Picture filters, brightness and contrast, HDR, and films decoded in software still go through the CPU.
- HEVC decodes on the video engine. Allwinner's library refuses HEVC on the H700 because it doesn't list that chip's version; Kino reports the version of a chip it does list (`src/cedar/cedardec.c`). All 120 frames of the 8-bit 720p test were identical to software decoding. 10-bit films come out as 8-bit.
- The GPU makes the colours and the size.
- The video engine halves 1080p before the CPU touches it.
- Where the CPU still scales, it scales to the screen's own size (720×480), not the 1152×768 layout size.
- The menus and a paused film are redrawn 10 times a second when nothing moves, not 60.

## Install

- **Pak Store:** has the original Kino, without H700 hardware decoding. Updating there replaces this build.
- **This fork:** build it (below) and unzip `dist/Kino.pak.zip` into `Tools/tg5040/Kino.pak/` (TrimUI) or `Tools/h700/Kino.pak/` (Anbernic H700) on your SD card.
- **In the main list, next to the consoles, with an icon (H700):** unzip it into `Emus/h700/KINO.pak/` instead of `Tools`, and copy this repository's `Roms` folder to the SD card. It adds `Roms/Kino (KINO)/` and `Roms/.media/Kino (KINO).png`. Keep the file inside `Kino (KINO)`: NextUI only lists folders with something in them, and because of its name **A** opens Kino straight away.

Put local videos in `Videos/` on the SD card (press **B** at `Videos` to browse the rest of the card). Settings, resume positions and cache are stored in `.userdata/<platform>/Kino/`.

## Controls

| Button | Browsing | Playing |
|---|---|---|
| **A** | Open / play / resume | Pause |
| **B** | Back (quit at top) | Stop and save position |
| **X** | Play from start (on the Jellyfin row: add or change server) | Skip intro / recap / credits (Jellyfin's marks, or chapters named Opening / Ending in a file on the card; the button fades after 5 s, X goes on working) |
| **Y** | Options | Options |
| **◄ ►** | Page (list) / move (grid) | Seek ±10 s |
| **▲** | Move up | Audio & subtitle picker |
| **▼** | Move down | Scrub progress bar (**A** to jump) |
| **L1 / R1** | Page up / down | Cycle picture filter |
| **L2 / R2** | **R2**: download from Jellyfin, or delete a download | Cycle aspect mode |
| **SELECT** (short press) | Sort the library | Toggle subtitles |
| **START** | Night dim: off, low, medium, high | The same |
| **MENU** (short press) | Quit | Quit (saves position) |
| **MENU + volume** | Screen brightness (NextUI) | Screen brightness (NextUI) |
| **SELECT + volume** | Colour temperature (NextUI) | Colour temperature (NextUI) |
| **Closing the lid** (H700) | Sleep | Pause and sleep |

With the lid closed the screen goes dark at once, and the device suspends after NextUI's *Suspend timeout*. While it charges, only the screen goes dark. When you open the lid, the film is paused where it was.

In Options, **L1 / R1** switch tabs and **X** opens the button guide.

## Troubleshooting

**Jellyfin isn't found:** Kino asks the network for the server (UDP port 7359). Servers in Docker without host networking, on another subnet or VLAN, or with *Enable auto discovery* turned off in Networking don't answer. When nothing answers (or with **X Add server** on the Jellyfin row), Kino asks for the server's IP address and port instead (▲▼ change a digit, ◀▶ move, A connects) and remembers it. A name can be set in `.userdata/<platform>/Kino/jellyfin.txt` on the SD card, e.g. `server=http://jellyfin.lan:8096` (a bare `server=192.168.1.20` gets `http://` and port `8096`).

**Logging in safely:** Kino has no `https://` yet, so films and the login travel unencrypted: use it on a network you trust, or through a VPN. The login is stored as plain text in `jellyfin.txt`: if you lose the card, remove the device in Jellyfin's dashboard. Before approving a code, check that the address under it is your server's.

Open an [issue](https://github.com/evolver79/nextui-kino-pak/issues) and attach `.userdata/<platform>/logs/Kino.txt` (or `Kino.prev.txt` from the previous run). Jellyfin API keys are automatically redacted from logs.

## Build

Requires Docker (x86_64 Debian bullseye cross-compiling to arm64) or, on Apple silicon, Apple's `container` (native arm64; the only one this fork has been tested with):

```sh
git clone --recursive https://github.com/Rhevin/nextui-kino-pak.git
cd nextui-kino-pak
build/build.sh    # builds static deps once, then build/out/kino
package.sh        # builds dist/Kino.pak.zip
```

Run `build/shots.sh` to render headless screenshots (`DOT_SCREEN=1280x720`, `720x480` or `720x720`).

## Licence

Kino's own code is MIT ([LICENSE](LICENSE)). Because the distributed binary statically links GPL components (FFmpeg and mpv), **the compiled program is GPL-2.0-or-later**. Third-party licences (libass, FreeType, FriBidi, HarfBuzz, cJSON, Doto, Geist, Noto Sans) are included in `licenses/` and packaged inside `Kino.pak`.

Portions of this software are copyright © 2023 The FreeType Project (www.freetype.org). All rights reserved.
