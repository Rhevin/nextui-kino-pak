# HEVC on the H700: how it decodes, and what was measured

Measured on 25 December 2026 on one Anbernic RG SP (BaseOS 1.7.2, kernel 4.9.170), unless marked *from the code* or *simulator*. Other H700 devices and firmware were not tested.

**HEVC is decoded by the video engine.** The kernel's interrupt counter for `cedar_dev` went up once for every picture (120 pictures, 120 interrupts; a clip with four slices per picture, 480) and by 0 in software.

## The way of a picture

```
file -> FFmpeg demuxer -> mpv -> hevc_cedar (src/cedar/cedardec.c)
     -> hevc_mp4toannexb -> compressed data copied to the engine's buffer      (the only copy)
     -> CedarC 1.2 -> video engine -> YV12 picture in ION memory
     -> its dma-buf -> EGLImage (src/gpu.c) -> GPU: colours, scaling -> screen
```

The picture is copied by the CPU only when the GPU refuses it, when more than 10 are out at once, with a filter, and for films wider than 1920 (*from the code*).

## What plays

| Film | Result |
|---|---|
| Main, 8-bit, 238p to 720p | Every picture identical to software |
| Main 10, 10-bit, also PQ | Identical to software with the two low bits cut off. The engine gives out 8 bits |
| 1080p, 8 and 10-bit, 60 fps, 40 Mbit/s | The engine halves the picture; at most 1 step from a 2x2 average |
| 4K, 8 and 10-bit | Decodes, halved to 1080p, copied by the CPU. Speed in Kino not measured |
| Open GOP, 15 reference pictures, slices, lossless, variable frame rate, odd sizes | Pass |
| 4:2:2, 4:4:4, 12-bit, all-intra profile | Refused, played in software |
| Size change within a file | Software from there on, no picture lost |

VP9 is refused by the library on this chip. MPEG-2 and MPEG-4 come out different from software. VP8 is identical, but not used.

## The chip version

`libvideoengine.so` takes HEVC only from the chip versions it lists. The H700 (0x33010) isn't one. Kino reports 0x31010 for that one version, and for HEVC only. Without it the library refuses HEVC; reporting 0x30111 opens it, and no picture comes out. H.264 keeps the real version.

## In numbers

Kino as a whole, 24 fps, sound on, 1512 MHz. CPU in % of one core.

| | Engine | Software |
|---|---|---|
| 480p | 9% | 59% |
| 720p | 10% | 82% |
| 1080p | 10% | 173% |
| 720p 10-bit | 10% | 178% |
| 1080p 10-bit | 10% | 337%, 12 pictures dropped in 12 s |

- Decoding alone, 1080p: 0.66 ms of CPU a picture on the engine, 85.5 ms in software. The engine reaches 171 fps, software 32.
- 1080p for a minute, automatic clock: 46 °C on the engine, 57 °C in software. Kino's own memory: 91 and 152 MB.
- The cache flush for each picture costs 0.03 to 0.09 ms: not worth avoiding.
- Before and after the changes of this branch: 9.0% and 9.1% (720p), 9.6% and 9.6% (1080p 10-bit).
- Not measured: power (the battery driver has no current reading) and how busy the GPU is.

## When something fails

Kino goes on in software, from the last keyframe, for the rest of the file: when the engine reports an error, when nothing comes out for 120 packets, or when the size changes. 45 jumps, 80 openings and four damaged files on the device: no crash, no hang, no memory or files left open. After damage, software shows nothing until the next keyframe, as FFmpeg does by default.

## Left open

- The engine library is closed. Another firmware could behave differently.
- After a failure up to 300 packets are kept to start from; with a keyframe further back, the picture waits for the next one (*from the code*).
- The pictures the engine still held at a failure are lost (3 in the *simulator*).
- Jellyfin is told 8-bit HEVC only (`src/jellyfin.c`), so a server converts 10-bit films this device could play.

## Tests

`test/cedar/sim.sh`: Kino against a pretended engine, GPU and Jellyfin server, 15 scenarios, on a computer. `test/cedar/device.sh`: the real thing, on the device, 15 minutes; `clips.sh` makes its clips from any film.
