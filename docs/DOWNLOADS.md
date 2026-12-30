# Jellyfin downloads: plan

2026-12-29. Steps 0 to 3 are built: films and episodes, as the original file or made small by the server, and how far they're
watched goes back to Jellyfin.

## The idea

A download becomes an **ordinary video file in `Videos/Downloads/`**, with its cover and subtitles next to it. (Not
`Videos/Jellyfin`: that would show right under Kino's own Jellyfin row, with the same name.) Kino
already browses, resumes, shows covers and plays the next episode for files on the card, so watching offline needs no
new screens. The files also work in other players, and can be deleted on a computer.

    Videos/Downloads/Film name (2024).mkv           + .jpg, .en.srt
    Videos/Downloads/Series name/Season 1/S01E03 Episode name.mkv

Characters exFAT/FAT32 can't store (`: ? * " < > | / \`) are taken out of the names.

## Using it

| Where | Button | What happens |
|---|---|---|
| A film or episode in Jellyfin | R2 | The download card |
| The same, already waiting or downloading | R2 | Card: "Stop this download?" |
| The same, already downloaded | R2 | Card: "Delete it from the card?" |
| Downloaded, in Jellyfin | A | Plays the file on the card, not the stream |

The download card:

    Film name (2024)
    SMALL
    Up to 1.9 GB
    22 GB free · takes about 40 min
    ◀▶ Original   A Download   B Back

- **Small:** the server converts to H.264, stereo, at most 720p and 2 Mbit/s. That's a limit: real films came to 0.9-1.8
  Mbit/s, so the card says "up to", and while it comes in, "about". One sound track: the language chosen in Options. Its
  subtitles come as files, also the ones inside the film, the languages chosen in Options first and 8 at most.
- **Original:** the file as it is. Offered only when the handheld can play it without conversion.
- Small is offered when it saves at least a fifth, or when there's no other way. The last choice is remembered; small at first.
- The time shows once Kino has measured the speed.

In lists and grids an item shows a mark: `▼ QUEUED`, `▼ 43%`, `▼ FAILED` or `ON CARD`. The Downloads folder in Videos shows
the per cent of the one coming in, and how many are left. Inside, it begins with everything that isn't done, in the order it
comes in: `The Crossing · Counterpart ▼ 55%`. Its card shows the time left and the
speed, for one that waits how long it takes. A opens the download card. A series' folder shows once it has something to play.
R2 on a file in `Videos/Downloads` deletes it, also without Wi-Fi.

## How it works

- **One queue, one file at a time**, on its own thread (`src/download.c`). The list is kept in
  `<user>/downloads.txt`: item id, path, size chosen, state, last position sent.
- **Kino has to be open.** Closing it pauses the queue; it goes on next time. Downloads also pause while a film
  streams from Jellyfin. That the handheld stays awake through a long download has to be checked on both devices.
- Kino says so: "Downloading while Kino is open" when one is started, and "Downloads wait while this plays" once a film from
  Jellyfin is on screen.
- **Original:** `/Videos/{id}/stream?static=true` with `Range`, so it goes on where it broke off.
- **Small:** the HLS stream Kino already asks for, one segment at a time, added to one `.ts` file. Only
  whole segments are written, and the list knows how many, so it goes on from there with a new converter. (Our FFmpeg has no muxers, so no MKV.)
  At 23.976 fps Jellyfin's playlist counts 3.003 s a segment, its converter makes them 3.000 s. Asked as listed, a converter that
  starts later in the film skips some (1.9 s after half an hour) and the film's last seconds never come. So Kino puts the real start
  in each address (`runtimeTicks`), and asks for the segments that aren't listed. Past the end the server sends the last seconds
  once more: a segment that isn't later than the one before ends the film.
- Written as `name.part`, flushed regularly, renamed when complete and the length is right.
- `jf_playback` keeps the session, sound tracks and subtitles in globals. Downloads need their own, or starting a film
  would stop the download's converter. This has to be split first.
- **Watched and position:** `resume.txt` stays the truth offline. The download list keeps the last place told to the
  server; what differs from `resume.txt` is sent, by the download thread, also in the middle of a download but not while a
  film streams. Only when it's further than the server's (the Brick's clock can be unset, so "newest wins" won't do), and
  seen is furthest: watching a film again doesn't move it on the server. It doesn't matter where the film was started.
- Closing Kino waits at most 3 s for the server; what wasn't sent goes the next time. A film deleted before its place was
  sent stays in the list as `owed` (not shown) until it is.

## What can go wrong

| Problem | What Kino does |
|---|---|
| Wi-Fi drops | Tries again after 5, 15, 60 s, then every 5 min; keeps what it has |
| Card full | Won't start without the size + 500 MB free; stops cleanly if it runs low |
| Films over 4 GB on a FAT32 card | Says so on the card, offers Small |
| Power cut in the middle | Only the `.part` file is at risk. The Brick's card has been damaged before, so writes are flushed and Kino closes the file before it quits |
| Film removed from the server | Marked as failed, the rest go on |
| The server fails to convert it | Four tries, then marked as failed. A piece missing at the very end is fine: the playlist can be a little longer than the film |
| Logged out | The queue waits for the login; downloaded films still play |

## Steps

Each step works on its own and is tested on the Brick and the RG35XX H before the next.

0. **Measure first:** download speed to the card on both, playing while downloading, and whether a joined `.ts`
   file seeks and scrubs well. If it doesn't, Small needs FFmpeg's MKV muxer.
1. *(done)* **One film or episode, original size.** Queue, resume after a break, marks, delete, cover and subtitles.
2. *(done)* **Small size**, converted by the server.
3. *(done)* **Positions and watched** back to Jellyfin.
4. **Whole seasons**, R2 on a season.
5. **Later, maybe:** keep the next 3 episodes ready and delete the seen ones.

Release after step 3. Tests run against the fake server (breaks, slow, full card, wrong length), then a real one.

## Measured (step 0, 2026-12-28)

| | Brick | RG35XX H |
|---|---|---|
| Original, written to the card | 2.8 MB/s | 6.0 MB/s |
| 1080p HEVC film from the card while downloading | 24 fps, CPU 61 -> 65 % | 24 fps, CPU 195 -> 199 % |

- The library: 1025 films and episodes; of 398 sampled, 325 can be downloaded as they are, 181 are over 4 GB, median
  3.6 GB.
- Resuming with `Range` gives the same bytes.
- The server converts at 2.8x (10-bit HEVC) to 4.1x (H.264) the film's speed, so Small waits for the server, not the
  Wi-Fi.
- A joined `.ts` made in two sessions plays, seeks and scrubs on both. At the join there is one extra frame and one
  "packet corrupt" line in the log; nothing shows. No MKV muxer needed.
- Ask with `SubtitleStreamIndex: -1` and external subtitle profiles: otherwise the server burns subtitles into the
  picture.

## Left out for now

Downloading with Kino closed, several sound tracks in Small, and https servers (Kino has no TLS yet).
