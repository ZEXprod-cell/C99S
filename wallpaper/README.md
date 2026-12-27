# C99S Wallpaper Engine — Standalone (FFmpeg-Free)

Media Foundation (WMF) is the **sole** video decoder. There is no ffmpeg / ffprobe
dependency anywhere in the source tree, and zero `ffmpeg`/`ffprobe` strings appear
in any produced `.exe`.

## Artifacts (built via MinGW x86-64)

- `wallpaper.exe`        — GUI wallpaper engine (windowed, `-mwindows`)
- `wallpaper_console.exe` — Console build of the same engine (`-mconsole`)
- `wallpaper_manager.exe` — GUI library/apply manager (`-mwindows`)

Total size ~1.5 MB (well under the 120 MB budget).

## Build

From the `wallpaper/` directory, run `build_mingw.cmd`:

```
> build_mingw.cmd
```

The script:
1. Runs `c99s.exe build <file>.C9S --emit-c` for `wallpaper.C9S`, `src/seam.C9S`,
   `thumbgen.C9S` and `bake.C9S` → C sources in `build/`.
2. Compiles `wallpaper_gen.c` + `runtime/c99s_rt.c` + `wmf_reader.c` (plus
   `tile_codec.c`, `gfx_present.c`) into `wallpaper.exe` and `wallpaper_console.exe`.
3. Compiles `thumbgen.C9S` into `thumbgen.exe` and `bake.C9S` into `bake.exe`.
4. Compiles `gui/main.c` into `wallpaper_manager.exe`.
5. Copies the built `.exe` files into `wallpaper/` and verifies that none of them
   contains ffmpeg/ffprobe strings.

Required libs (linked): `mfplat mfuuid mfreadwrite ole32 oleaut32 uuid user32 gdi32 advapi32 shell32 shlwapi dwmapi powrprof winmm`.

## WMF is the only decoder

- `wmf_reader.c` uses `IMFSourceReader` → `MFVideoFormat_RGB32`, with
  `MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS` set so WMF selects DXVA2 hardware
  decode when available (no CPU↔GPU round trips).
- `wallpaper.C9S` calls only `wmf_reader_*` functions. The legacy
  `--ffmpeg`/`--decoder=ffmpeg` CLI is kept for compatibility but returns success
  without touching ffmpeg (`use_wmf == 2` returns 0).
- `telemetry.c` probes resolution/fps from `video_res.flag` / built-in asset
  fast-paths instead of ffprobe.

## Production hardening (wallpaper.C9S)

- DWM VSync frame pacing via `DwmGetCompositionTimingInfo` (present at VSync).
- Power management: `SetThreadExecutionState(ES_DISPLAY_REQUIRED)` keeps the
  display on; `GetSystemPowerStatus` detects battery-saver (flag `0x08`) to pause.
- Fullscreen idle detection pauses playback when a fullscreen foreground window
  is active.
- Logging path: no memory leaks (`free()` after every `malloc`), correct
  `CreateFileA` flags (`0x40000000` = `FILE_APPEND_DATA`).

## Verification

After building, confirm ffmpeg-freedom and WMF presence:

```
strings wallpaper.exe        | findstr /i "ffmpeg ffprobe"   -> must be empty
strings wallpaper.exe        | findstr /i "wmf mfplat"       -> present
strings wallpaper_console.exe| findstr /i "ffmpeg ffprobe"   -> must be empty
strings wallpaper_manager.exe| findstr /i "ffmpeg ffprobe"   -> must be empty
```

All three PE binaries are clean: 0 ffmpeg/ffprobe strings, WMF symbols present.

## Thumbnails (thumbgen.exe)

`wallpaper_manager.exe` shows covers from `thumbnails\<id>.bmp` and cannot create
them by itself. `thumbgen.exe` (source: `thumbgen.C9S`, decoder: `wmf_reader.c`,
no ffmpeg) reads `library_manifest.txt`, decodes one frame of every video that
has no cover yet and writes a 640x360 BMP (16:9 centre crop).

```
thumbgen.exe        create missing covers
thumbgen.exe /f     re-create all covers
thumbgen.exe /q     no message box at the end
```

Log: `thumbgen.log`. If covers come out upside down, create an empty
`thumb_flip.flag` next to `thumbgen.exe`. Restart the manager afterwards.

## Video does not start / wallpaper disappears

Open `wallpaper.log` (it now really appends). Typical lines:

- `video: first frame decoded` - playback works.
- `video: decoder failed (no frames) - codec missing?` - Windows cannot decode
  this file (usually HEVC/H.265 without the "HEVC Video Extensions"). The
  engine falls back to the procedural scene instead of exiting. Re-encode the
  clip to H.264 (MP4), 1920x1080, 30 fps.
- `video: no frame within 20 s, giving up` - decoder hung (4K HEVC in software).
- `video: Media Foundation cannot open the file` - unsupported container
  (WebM/MKV/GIF need a conversion to MP4).
- `video: decoder rows are bottom-up, presenting flipped DIB` - orientation
  handled automatically.

`thumbgen.exe` doubles as a decoder test: if it reports
`FAILED (no frame decoded ...)` for a video, the wallpaper cannot play it either.

## Lag / high CPU / high RAM / big cache: bake the video once (bake.exe)

Decoding a 4K HEVC clip, scaling it and comparing whole frames every frame is
done by the CPU (no GPU decoder is used) and needs hundreds of MB of RAM. The
baker does all of that ONCE, offline:

1. decodes the clip through Media Foundation,
2. scales/crops it to your screen size ("cover"), so there is no scaling at run time,
3. cuts every frame into 16x16 tiles and keeps ONLY the tiles that really
   changed (largest channel difference > tolerance), so static regions are
   written once and never touched again,
4. compresses those tiles (near-lossless prediction + adaptive range coder) and
   writes `cache\<key>.c9v` (key = hash of the video file content, so a copy or
   hard link made by the manager finds the same cache).

At run time `wallpaper.exe` finds the cache, reads a few KB per frame, decodes
the changed tiles into one framebuffer and repaints only the changed
rectangles. No decoder process, no 4K buffers, no scaling.
Log line: `video: baked cache in use - no decoder running`.

```
bake.exe                    bake every video in library\ (asks for the mode)
bake.exe "C:\x\clip.mp4"    bake one file (or drag a file onto bake.exe)
  /m:N      compression mode 4..0 (default 2; asked interactively if omitted)
  /t:N      raw tolerance 0..16 instead of a mode (advanced)
  /fps:N    frame rate cap (default 30; /fps:60 for 60 fps, /fps:24 smaller)
  /res:WxH  target size (default: primary screen size)
  /f        re-bake even if a cache exists
  /q        no questions, no "press a key" (uses mode 2 unless /m: is given)
```

### Compression modes 4 - 3 - 2 - 1 - 0

The mode is the largest error a pixel may have against the original (out of 255).
Larger error = fewer tiles count as "changed" and the numbers are coarser, so the
cache gets smaller.

| mode | name     | max error | 11 s sample clip, 1080p, 30 fps |
|------|----------|-----------|---------------------------------|
| 4    | smallest | 8 / 255   | ~ 5.7 MB                        |
| 3    | small    | 6 / 255   | ~ 6.6 MB                        |
| 2    | balanced | 4 / 255   | ~ 10 MB (default)               |
| 1    | fine     | 2 / 255   | ~ 12 MB                         |
| 0    | lossless | 0 (exact) | ~ 26 MB                         |

Sizes depend on how much of the picture really moves, on the resolution and on
the frame rate (a static wallpaper with a small animated part is far smaller).
Modes 4 and 3 can show faint steps in very dark smooth gradients - check them by
eye; modes 2..0 are visually clean. Delete `cache\` to free the space; caches
made by an older bake.exe are re-baked automatically.

* Run `bake.exe` once after adding videos. Without a cache the engine still
  plays the file by live decoding (heavy) and logs
  `video: no baked cache for this file - live decode`.
* If your screen resolution changes, run `bake.exe /f` (the engine still works
  with the old cache, but has to scale every frame).
* Format (`.c9v`, version 2): 64-byte header, then records (key frame, per-frame
  tile deltas, a loop-back delta so the loop is seamless). See the top of `bake.C9S`.
