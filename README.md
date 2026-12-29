# Blood Effects

Blood Encoder is an experimental macOS exporter for After Effects and Premiere Pro. For straight cuts it reads the saved edit, checks the source clips and encodes the chosen frames directly. For effects and compositing, Adobe renders the pictures. Blood also includes a tool that compares two finished movies frame by frame.

**On one 10-minute 4K edit, After Effects took 7m 13s and Blood Match took 4m 22s.** Peak measured process memory went from 34.0 GB to 2.8 GB. All 18,000 decoded frames and 28,126 stored AAC packets matched. The MP4 containers had different metadata.

[Build from source](#build-from-source) · [Export a project](#export-a-project) · [Inspect the measurements](Benchmark/results/) · [Recreate the test](Benchmark/)

[![After Effects peaked at 34.0 GB and Blood Match at 2.8 GB on one 4K cuts-only export.](Benchmark/results/after-effects/memory.svg)](Benchmark/results/after-effects/memory.csv)

## What the measurements mean

We used a synthetic 3840 × 2160, 30 fps, 8-bit Rec.709 timeline with five reordered two-minute clips on an Apple M5 Pro. Each comparison uses the same edit and source within that pair. The Premiere and After Effects jobs used different input encodes and output bitrates.

| Workflow | Adobe | Blood | Decoded frames matching Adobe |
|---|---:|---:|---:|
| After Effects · Match · 15 Mbps | 433.33 s | 261.70 s | 18,000 / 18,000 |
| Premiere Pro · Automatic · 76 Mbps | 258.69 s | 269.58 s | 18,000 / 18,000 |
| Premiere Pro · Fast cuts · 76 Mbps target | 258.69 s | 52.09 s | 0 / 18,000 |
| Premiere Pro · Reuse original video | 258.69 s | 26.21 s | 0 / 18,000 |

Premiere Automatic took 11 seconds longer in this run. Fast cuts uses different compression. Reuse keeps the source pictures and requires independent picture groups at edit boundaries. The 26-second result used a compatible master that already existed. Creating one just for this export took another 277 seconds.

The After Effects measurement comes from Blood 0.9 Match. The Premiere results come from 0.10. Peak memory is sampled physical footprint, measured in decimal GB here. It excludes some services and GPU memory. These are individual results on cuts, with no claim about performance on arbitrary compositions. See [raw results and test conditions](Benchmark/results/) for cold inputs, audio, repeat measurements and scope.

## Build from source

This is a developer preview for Apple silicon. The tested setup used macOS 26.4.1, Xcode with Swift 6 and Rez, [Blood 0.0.25](https://github.com/anomalyco/blood/releases/tag/v0.0.25) on PATH, and Homebrew FFmpeg 8 with development headers under `/opt/homebrew`. Use Python 3.11 or newer. The tests also use NumPy and Node.js.

### Command-line tools

The encoder, revision tool and comparator build without an Adobe SDK or a running editor.

```sh
git clone https://github.com/potatoman03/bloodeffects.git
cd bloodeffects
./rebuild.sh workers
Encoder/bin/blood-encoder --help
Encoder/bin/blood-compare --help
```

Try a four-second export in a new directory. The ranges are zero-based and exclude the last frame. This example swaps the first and second halves.

```sh
demo="$(mktemp -d)"
bash Benchmark/source.sh "$demo/source.mp4" 4
Encoder/bin/blood-encoder h264 "$demo/source.mp4" "$demo/cuts.mp4" 15 '60:120,0:60' ae192
ffprobe -v error -select_streams v:0 -show_entries stream=width,height,nb_frames "$demo/cuts.mp4"
```

### App and host adapters

Install the Adobe SDKs separately. The app embeds the Premiere exporter, so a full build needs the Premiere Pro C++ SDK. Set `AE_EX` as well to build the After Effects Render Queue output module.

```sh
export PRH="/path/to/Premiere Pro SDK/Examples/Headers"
export AE_EX="/path/to/After Effects SDK/Examples"
./rebuild.sh
```

The locally signed app is in `Encoder/dist/Blood Encoder.app`. The host bundles are in `Native/dist`. To build the optional After Effects menu with Rust and Cargo, run `./AfterEffects/package.sh` after building the workers. Its plug-in goes in `AfterEffects/dist`. The build scripts leave your Adobe installations alone. Local binaries are ad hoc signed and unnotarized. They depend on local Homebrew libraries.

## Export a project

**After Effects.** For a saved cuts-only 8 bpc composition, save and quit After Effects, then add the trusted `.aep` in Blood Encoder. Select the original footage, H.264 and **Match After Effects**. Match the reference bitrate. For matching stereo AAC, quit Media Encoder and enable **Match AAC audio using Adobe Media Encoder**. Blood opens a background After Effects 2027 reader. Media Encoder 2027 handles the matching audio. For animated layers, effects or mixed audio, render through Adobe's Render Queue. The optional Blood Output module can encode Adobe-rendered frames.

**Premiere Pro.** Save the project, keep media online and quit Media Encoder. Add a trusted `.prproj` in Blood Encoder and choose **Premiere**. Start with **Automatic** and **Adobe AAC**. Select the full saved sequence at the project root. The app stages its exporter in a dedicated Media Encoder session. For in-editor use, the separate format is **Blood Render H.264**. The 0.10 results used the Adobe SDK harness and Media Encoder with Premiere projects. The new in-editor menu still needs a live test after a normal Premiere restart.

The matched path targets progressive, square-pixel, constant-rate 8-bit Rec.709 sources and stereo 48 kHz audio. Keep original media unchanged until the job finishes. Use Adobe's full render for unsupported edits, HDR, alpha, interlaced delivery, embedded captions or multichannel mastering.

## Verify output

Use **Compare** in the app or run the comparator against your own stock Adobe render. An independent second Adobe render helps identify frames that vary even between reference exports.

```sh
Encoder/bin/blood-compare --exact adobe.mp4 blood.mp4 > comparison.json
./check-export adobe.mp4 blood.mp4 --repeat adobe-second.mp4 --report repeat-check.json
```

Exit code 0 indicates an exact comparison, 3 a difference in strict mode and 1 an invalid comparison. Inspect timestamps, color tags, individual frames and audio. An average SSIM score can hide a bad cut.

Run `./script/test.sh workers` after a worker build. Run `./script/test.sh` after the app build with the corresponding SDK paths set. The tests use synthetic media and SDK host simulations. They do not launch an Adobe editor.

## Source map

- [Encoder](Encoder/) contains the Blood orchestration, C media pipeline, modified x264, SwiftUI app, project scripts and Premiere commands.
- [Native](Native/) contains the Blood stream library and the Objective-C++ exporter and output module.
- [AfterEffects](AfterEffects/) provides the optional Rust menu adapter and packages the six ExtendScript commands.
- [RevisionEngine](RevisionEngine/) handles compatible reorders and selective updates.
- [Verifier](Verifier/) checks decoded samples, tags, timing and audio.

The combined encoder worker and its modified x264 code are provided under the GNU GPL v2 or later. See the [third-party notices](Third-party%20notices.md), [license](Encoder/ThirdParty/x264/COPYING) and [codec changes](Encoder/ThirdParty/x264/CHANGES-BLOOD.md). This independent project includes no Adobe SDK, application, license or user media.
