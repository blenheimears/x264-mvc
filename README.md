# x264-MVC

**Experimental stereoscopic H.264/MVC encoding in the stock x264 command-line encoder.**

x264-MVC is a fork of [x264](https://code.videolan.org/videolan/x264) that adds opt-in, two-view **Multiview Video Coding (MVC)** support. It retains x264's standard CLI, presets, rate control, motion estimation, SIMD optimizations, and other performance-critical encoding code. Without `--mvc`, the ordinary AVC/2D encoding path is used.

The goal is a maintainable, upstream-friendly extension rather than a separate MVC encoder with its own command-line interface. Changes specific to stereo encoding are kept in the `mvc/` directory where possible.

> [!WARNING]
> **Experimental software.** MVC streams have been exercised with an independent software decoder and on a Sony UBP-X700 Blu-ray player, but there is no guarantee that the encoded stream is 100% spec-compliant or that it will play on all players.

## Features

- **Stock x264 frontend:** existing 2D commands, presets, input modules, video filters, and output options remain available. A representative 2D regression vector was byte-identical to unmodified x264; this is **not** a claim that every option combination has been exhaustively checked.
- **Stereoscopic encoding:** one AVC-compatible base view and one MVC dependent view, encoded using x264's existing prediction and coding machinery.
- **Inter-view prediction:** uses the reconstructed base view as a dependent-view reference for I/IDR, P, and B pictures. Each picture type can be enabled or disabled independently; all are enabled by default.
- **Stereo input layouts:** side-by-side, top/bottom, alternating frames, or two separate source files.
- **Elementary stream output:** a combined Annex B MVC stream or separate base-view `.264` and dependent-view `.mvc` streams.
- **Platform support:** the fork carries a Nix flake for x86-64 and AArch64 Linux; other platforms use x264's normal build system subject to platform testing.

## Build

### Linux / other Unix-like systems

Install the usual x264 build tools (C compiler, Make, and an assembler such as NASM on x86/x86-64). The stock x264 build detects optional input libraries, including FFmpeg/libavformat and libswscale, when present.

```sh
./configure --enable-static --disable-opencl
make -j"$(nproc)" x264
./x264 --help
```

Run the included regression suite:

```sh
python3 tests/test_stock_cli_mvc.py ./x264
```

To additionally compare 2D output against a separately compiled copy of unmodified x264:

```sh
STOCK_X264=/path/to/stock/x264 python3 tests/test_stock_cli_mvc.py ./x264
```

### Nix / NixOS

```sh
nix build .#x264-mvc -L
./result/bin/x264 --help
nix flake check -L
```

The package selects NASM explicitly on x86-64 and preserves x264's existing assembly optimizations. The flake installs available documentation files if present; it does not require any particular `README`, `LICENSE`, `COPYING`, or `AUTHORS` filename. A complete NixOS build has **not** been verified in the development environment.

## Usage

The executable is **`x264`**, not `x264-mvc`. Normal x264 syntax still applies; MVC options are additive and use the `--mvc-` prefix.

### Standard 2D H.264/AVC

```sh
x264 --preset slow --crf 20 -o film.264 film.y4m
```

### Combined stereoscopic MVC stream

For full-resolution side-by-side input (for example, 3840×1080 containing two 1920×1080 views):

```sh
x264 --mvc --mvc-layout sbs \
  --preset medium --crf 20 \
  -o stereo.264 stereo-sbs.y4m
```

### Separate AVC and dependent MVC streams

```sh
x264 --mvc --mvc-layout sbs \
  --preset slow --crf 18 \
  -o base.264 --mvc-dependent dependent.mvc stereo-sbs.y4m
```

These files contain elementary streams, **not** an M2TS, SSIF, or finished Blu-ray 3D structure.

### Other stereo layouts

```sh
# Top/bottom
x264 --mvc --mvc-layout tb -o stereo.264 top-bottom.y4m

# Alternating left/right frames
x264 --mvc --mvc-layout frames -o stereo.264 alternating.y4m

# Two independent eye files, using stock x264 input modules
x264 --mvc --mvc-layout separate --mvc-right right.y4m \
  -o stereo.264 left.y4m
```

```sh
# Right eye first, here on top: the output still has the usual order
x264 --mvc --mvc-layout tb --mvc-swap-eyes -o stereo.264 right-left.y4m
```

For alternating-frame input, the inferred output frame rate is half the input rate unless you specify `--fps`. In MVC mode, stock `--frames` and `--seek` count **stereo pairs**, not individual eye frames.

### Full and half size input

The encoder takes **full-size** input directly and never scales:

| Input | `--mvc-layout` | Each eye in the output |
| --- | --- | --- |
| Full side by side, 3840x1080 | `sbs` | 1920x1080 |
| Full top/bottom, 1920x2160 | `tb` | 1920x1080 |
| Alternating pictures or two files, 1920x1080 | `frames`, `separate` | 1920x1080 |
| Half side by side, 1920x1080 | `sbs` | 960x1080, squeezed |
| Half top/bottom, 1920x1080 | `tb` | 1920x540, squeezed |

Half-size video has to be stretched to full size first, for example with ffmpeg.

### Inter-view prediction controls

All inter-view prediction modes are enabled by default. Disable a particular picture type without affecting the others:

```sh
# Disable only inter-view prediction on dependent I/IDR pictures
x264 --mvc --mvc-no-inter-i -o stereo.264 stereo-sbs.y4m

# Disable all inter-view prediction, then re-enable it only for P pictures
x264 --mvc --mvc-no-inter --mvc-inter-p \
  -o stereo.264 stereo-sbs.y4m
```

Flags are applied in command-line order.

| Option | Description |
| --- | --- |
| `--mvc` | Enable stereoscopic MVC encoding |
| `--mvc-layout sbs\|tb\|frames\|separate` | Select stereo input format (default: `sbs`). Each eye keeps the size it has in the input, see [full and half size](#full-and-half-size-input) |
| `--mvc-right FILE` | Second-eye input for the `separate` layout |
| `--mvc-swap-eyes` | The input has the right eye first (left or top half, first picture, or first file): exchange the eyes, so that the output has the left eye first as usual |
| `--mvc-no-bluray-compat` | Write plain Annex H. By default every MVC stream has the structure Blu-ray 3D asks for, which other decoders read as well: timing messages for the second view, and no prefix NAL units |
| `--mvc-no-empty-planes` | Leave out the [3D planes](#3d-planes-subtitles-in-depth) unless one has a depth |
| `--mvc-dependent FILE` | Write dependent-view MVC NAL units to a separate file |
| `--mvc-inter` / `--mvc-no-inter` | Enable / disable inter-view prediction for all picture types |
| `--mvc-inter-i` / `--mvc-no-inter-i` | Enable / disable inter-view prediction for dependent I/IDR pictures |
| `--mvc-inter-p` / `--mvc-no-inter-p` | Enable / disable inter-view prediction for dependent P pictures |
| `--mvc-inter-b` / `--mvc-no-inter-b` | Enable / disable inter-view prediction for dependent B pictures |
| `--mvc-combined-bitrate KBPS` | Average bitrate target for both views together |
| `--mvc-combined-vbv-maxrate KBPS` / `--mvc-combined-vbv-bufsize KBIT` | Peak rate and buffer for both views together |
| `--mvc-split auto\|even\|1-99` | How the views share them: by need of the content (default), evenly, or a fixed percentage for the base view |
| `--mvc-bluray3d` / `--mvc-bluray3d-max` | Presets for Blu-ray 3D, see below |

For additional encoder options, run `x264 --fullhelp`. The normal 2D x264 options are not replaced by a custom frontend.

### Blu-ray 3D presets

| | `--mvc-bluray3d` | `--mvc-bluray3d-max` |
| --- | --- | --- |
| For | discs and players that read 48 Mb/s for everything together | the most the Blu-ray 3D format allows: 48 Mb/s per view, 64 Mb/s together |
| Peak of both views together | 40000 kb/s | 60000 kb/s |
| Buffer of both views together | 20000 kbit | 20000 kbit |
| Deblocking filter | on | off while the peak is above 48000 kb/s, as the format requires |
| The same in both | level 4.1, 6 slices per view, 3 B pictures, 3 references per view, a keyframe every second, offset metadata with all 32 3D planes (empty unless you [set depths](#3d-planes-subtitles-in-depth)), no view above 40000 kb/s, no inter-view prediction of B pictures | |

```sh
x264 --mvc-bluray3d --mvc-layout tb --preset slower --crf 18 --fps 24000/1001 \
  -o movie.mvc top-bottom.y4m
```

#### What each preset sets

They are presets, nothing more: each writes exactly the same stream as its options by hand. At 23.976 fps, `--mvc-bluray3d` is:

```sh
x264 --mvc --mvc-no-inter-b --bluray-compat --aud --pic-struct \
  --level 4.1 --slices 6 --bframes 3 --ref 3 --weightp 1 --sar 1:1 --keyint 24 \
  --vbv-maxrate 40000 --vbv-bufsize 20000 \
  --mvc-dependent-vbv-maxrate 40000 --mvc-dependent-vbv-bufsize 20000 \
  --mvc-combined-vbv-maxrate 40000 --mvc-combined-vbv-bufsize 20000 \
  --fps 24000/1001 --mvc-layout tb --preset slower --crf 18 -o movie.mvc top-bottom.y4m
```

and `--mvc-bluray3d-max` is:

```sh
x264 --mvc --mvc-no-inter-b --bluray-compat --aud --pic-struct \
  --level 4.1 --slices 6 --bframes 3 --ref 3 --weightp 1 --sar 1:1 --keyint 24 --no-deblock \
  --vbv-maxrate 40000 --vbv-bufsize 20000 \
  --mvc-dependent-vbv-maxrate 40000 --mvc-dependent-vbv-bufsize 20000 \
  --mvc-combined-vbv-maxrate 60000 --mvc-combined-vbv-bufsize 20000 \
  --fps 24000/1001 --mvc-layout tb --preset slower --crf 18 -o movie.mvc top-bottom.y4m
```

Only the frame rate, the layout and the files are not part of a preset.

| Option | Why |
| --- | --- |
| `--level 4.1`, `--slices 6` | Required by the format |
| `--preset slower`, `--crf 18` | Speed and quality, see below |
| `--bframes 3`, `--ref 3` | The most it allows: both views together may keep 6 pictures |
| `--keyint 24` | One second, the longest it allows: 60 at 59.94 fps, 50 at 50 |
| `--weightp 1` | The strongest weighted prediction of x264's Blu-ray mode. With `--preset ultrafast` it stays 0 |
| `--mvc-no-inter-b` | B pictures of the second view are not predicted from the first view |
| `--aud`, `--pic-struct`, `--sar 1:1` | Markers a disc player expects, and square pixels |
| `--bluray-compat` | x264's own Blu-ray mode. In MVC it also tells when a setting is outside the 3D format, and makes a stream that breaks its buffer an error |
| `--mvc-combined-vbv-maxrate`, `-bufsize` | Peak and buffer of both views together |
| `--vbv-maxrate`, `--mvc-dependent-vbv-maxrate` and their `-bufsize` | The most one view may take of that |
| `--no-deblock` | Required above 48000 kb/s |

#### Quality, speed and limits

| Setting | What it decides |
| --- | --- |
| `--crf` | **How good the picture is.** Lower is better and larger. Each scene gets the bits it needs for that quality |
| `--preset` | **How hard the encoder works.** Slower gives a smaller file at about the same quality, or a better picture at the same bitrate |
| Peak and buffer | **The ceiling** a player can read. It only cuts in where a scene would need more |

The presets use `--preset slower --crf 18` instead of x264's `medium` and 23: a disc has room for more than 23 uses, and a film is encoded once. What more bits give, on four seconds of a 1080p animated film with `--mvc-bluray3d`:

| `--crf` | Both views, average | SSIM of the base view |
| --- | --- | --- |
| 23 | 6.0 Mb/s | 17.9 dB |
| 18 | 12.0 Mb/s | 19.6 dB |
| 16 | 16.3 Mb/s | 20.4 dB |
| 14 | 22.6 Mb/s | 21.2 dB |
| 12 | 31.9 Mb/s | 22.0 dB |
| 10 | at the limit | 22.6 dB |

Other films need more or less for the same quality. To fill a disc instead, give an average with `--mvc-combined-bitrate` and two passes.

Every option given explicitly overrides a preset, with a warning when the result leaves the format. Without a preset nothing is limited. The values follow the public [BDA white paper 2.B, July 2011](https://web.archive.org/web/2012/http://www.blu-raydisc.com/assets/Downloadablefile/BD-ROM-AV-WhitePaper_110712.pdf), chapter 6 and Annex A. It has three picture formats in 3D: 1920x1080 at 23.976, 1280x720 at 59.94 and 1280x720 at 50.

### 3D planes: subtitles in depth

A Blu-ray 3D player moves subtitles and menus towards the viewer or away by the depth of a **3D plane**, one value for every picture. These options write the depths while encoding, so nothing has to be changed afterwards. They work with any MVC settings, with or without a preset. All 32 planes are always written; those without a depth are empty, so that it can still be set later. That costs about 6 kb/s; `--mvc-no-empty-planes` leaves them out. The options take the same values and files as [3DPlaneForge](https://github.com/NTM-3D/3DPlaneForge) and give the same result.

| Option | Meaning |
| --- | --- |
| `--mvc-plane PLANES:DEPTH` | Fixed depth, from -127 to 127. `PLANES` is `5`, `0-3` or `0-3,7`. Can be repeated |
| `--mvc-plane PLANES:MIN:MAX:INTERVAL` | Sweep between two depths, one step every `INTERVAL` pictures |
| `--mvc-plane-job FILE` | Batch job (JSON) with fixed depths and sweeps |
| `--mvc-plane-json PATH` | Depth of every picture from plane JSON: one file, or a directory with `3D-Plane-NN.json` |
| `--mvc-plane-ofs PATH` | The same from OFS: one file, or a directory with `3D-Plane-NN.ofs` |
| `--mvc-plane-target PLANES` | Where the JSON or OFS planes go: the first of a row, or one plane for each. Without it they keep their numbers |
| `--mvc-plane-fill DEPTH` | Accept JSON or OFS planes of another length than the video. A shorter one goes on with this depth, a longer one gets it everywhere |
| `--mvc-plane-force` | Write depth 0 as +1 |

```sh
# Plane 0 at depth 5, planes 1 to 3 at -10
x264 --mvc-bluray3d --mvc-layout tb --mvc-plane 0:5 --mvc-plane 1-3:-10 -o movie.mvc top-bottom.y4m

# The planes of a disc, exported with 3DPlaneForge, and a fixed one besides
x264 --mvc-bluray3d --mvc-layout tb --mvc-plane-json planes.json --mvc-plane 31:8 -o movie.mvc top-bottom.y4m
```

- Depth 0 marks an empty plane and is refused, as in 3DPlaneForge.
- A plane can be set only once; the sources can be combined as long as they name different planes.
- Everything is checked before encoding starts. With piped input the length of the video is not known then: a plane that turns out too short is empty at the end (or gets the fill depth), one that is too long is cut, and the encoder says so.
- A message holds the depths of at most 127 pictures. Discs have one per keyframe; with a longer keyframe distance the encoder writes more of them in between, as 3DPlaneForge does.
- A subtitle track uses a plane only when the disc says so: `3d-plane=N` for the track in tsMuxeR, or `-set-sub-plane` in 3DPlaneForge.

## Current limitations

- MVC encoding supports **progressive 8-bit YUV 4:2:0** pictures. Input formats that require conversion depend on the enabled x264 input modules and filters.
- Only **two views** are supported: one AVC base view and one MVC dependent view.
- MVC output is **raw Annex B** only; disc structures, transport-stream multiplexing, and Blu-ray 3D authoring are outside this program's scope.
- To keep eye GOPs synchronized, MVC mode disables adaptive B-frame placement, scenecut insertion, and open GOP. The normal 2D path is not subject to these MVC restrictions.
- Inter-view references currently require slice-based threading and can change encode throughput. Per-view decoded-picture-buffer limits also apply.
- `--qpfile`, pulldown, VFR, interlaced encoding, and timecode output are not currently supported in MVC mode.
- Dependent-view I/IDR pictures using inter-view prediction are coded through MVC P-slice syntax with a reconstructed base-view reference. Discs with such pictures play on a PlayStation 3; other players may differ.
- Software decoding tests and a small number of bit-identical 2D comparisons do not establish comprehensive H.264/MVC conformance or 100% CLI equivalence across every build and option combination.

For implementation details and additional constraints, see [README-MVC.md](README-MVC.md).

## Development and testing

- `x264.c`: small extensions to the original CLI option parsing and encode dispatch.
- `mvc/`: MVC input coordination, output NAL handling, and related glue.
- `encoder/`, `common/`, and `x264.h`: targeted extensions for reconstructed-view references, MVC bitstream signaling, and prediction.
- `tests/test_stock_cli_mvc.py`: stock 2D CLI regression, stereo layouts, combined/split outputs, and I/P/B prediction-switch smoke tests. `tests/test_mvc_bluray3d.py` covers the presets and the shared limits. Optional `STOCK_X264` and `MVC_DECODER` environment variables enable additional external comparisons and software decoder checks.

Contributions are welcome, particularly around independent conformance testing, reference-picture-list correctness, performance profiling, wider stock-x264 regression coverage, and real-player compatibility. Please include a reproducible test case and note whether a change affects 2D encoding, MVC encoding, or both. No upstream acceptance or certification is implied.

## License and attribution

x264-MVC is derived from the x264 project. Upstream authorship and copyright notices are retained, and fork additions are distributed under **GNU GPL version 2 or later**. See [LICENSE](LICENSE), the original [COPYING](COPYING), and [AUTHORS](AUTHORS). x264 may also be available from its copyright holders under separate commercial terms; this fork does **not** grant such a license.

This implementation does not incorporate source code from the JMVC reference encoder. Open-source copyright licenses do **not** themselves grant AVC/MVC patent rights; evaluate the legal and interoperability requirements for your use case separately.
