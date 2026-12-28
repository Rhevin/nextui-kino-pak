# Jellyfin downloads: plan

2026-12-28. Steps 0 and 1 are built: one film or episode at a time, as the original file.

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

    Download
    Film name (2024)
    Size      < SMALL · about 1.8 GB >        (◀ ▶: Small / Original)
    Free on the card: 22 GB
    A download   B cancel

- **Small:** the server converts to H.264, stereo, 2 Mbit/s, at most 720p. A two-hour film is about 1.8 GB.
- **Original:** the file as it is. Offered only when the handheld can play it without conversion.
- The last choice is remembered.

In lists and grids an item shows a mark: `▼ QUEUED`, `▼ 43%`, `▼ FAILED` or `ON CARD`. The Jellyfin row in Videos shows the
per cent of the one coming in, and how many are left. R2 on a file in `Videos/Downloads` deletes it, also without Wi-Fi.

## How it works

- **One queue, one file at a time**, on its own thread (`src/download.c`). The list is kept in
  `<user>/downloads.txt`: item id, path, size chosen, state, last position sent.
- **Kino has to be open.** Closing it pauses the queue; it goes on next time. Downloads also pause while a film
  streams from Jellyfin. That the handheld stays awake through a long download has to be checked on both devices.
- **Original:** `/Videos/{id}/stream?static=true` with `Range`, so it goes on where it broke off.
- **Small:** the HLS stream Kino already asks for, one segment at a time, added to one `.ts` file. The position is
  saved after each whole segment, so it can go on from there. (Our FFmpeg has no muxers, so no MKV.)
- Written as `name.part`, flushed regularly, renamed when complete and the length is right.
- `jf_playback` keeps the session, sound tracks and subtitles in globals. Downloads need their own, or starting a film
  would stop the download's converter. This has to be split first.
- **Watched and position:** `resume.txt` stays the truth offline. When the server answers again, positions that changed
  are sent, and only when they're further than the server's (the Brick's clock can be unset, so "newest wins" won't do).

## What can go wrong

| Problem | What Kino does |
|---|---|
| Wi-Fi drops | Tries again after 5, 15, 60 s, then every 5 min; keeps what it has |
| Card full | Won't start without the size + 500 MB free; stops cleanly if it runs low |
| Films over 4 GB on a FAT32 card | Says so on the card, offers Small |
| Power cut in the middle | Only the `.part` file is at risk. The Brick's card has been damaged before, so writes are flushed and Kino closes the file before it quits |
| Film removed from the server | Marked as failed, the rest go on |
| Logged out | The queue waits for the login; downloaded films still play |

## Steps

Each step works on its own and is tested on the Brick and the RG35XX H before the next.

0. **Measure first:** download speed to the card on both, playing while downloading, and whether a joined `.ts`
   file seeks and scrubs well. If it doesn't, Small needs FFmpeg's MKV muxer.
1. *(done)* **One film or episode, original size.** Queue, resume after a break, marks, delete, cover and subtitles.
2. **Small size**, converted by the server.
3. **Positions and watched** back to Jellyfin.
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
