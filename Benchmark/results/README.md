# What we measured

The test was a ten-minute 4K30 timeline of five reordered two-minute sections. The source contains moving synthetic texture, numbered frames and stereo timing pulses. We ran Adobe 27.0.1 on an Apple M5 Pro with 64 GB of memory and macOS 26.4.1. All speed ratios use Adobe time divided by Blood time.

## After Effects 27.0.1 and Blood 0.9 Match

| Measurement | After Effects | Blood Match |
|---|---:|---:|
| Elapsed time | 433.33 s | 261.70 s |
| Peak process footprint | 34.01 GB | 2.80 GB |
| Video target | 15 Mbps | 15 Mbps |
| Frames | 18,000 | 18,000 |
| Stored AAC packets | 28,126 | 28,126 |

The [timing and footprint record](after-effects/run.json) shows 171.63 seconds saved, or 39.6% less time. Peak measured footprint fell by 91.8%. Decimal GB here means 1,000,000,000 bytes. Blood reads the saved composition, then encodes from the source. [Opening the composition](after-effects/import.json) took 4.86 seconds. Both [Adobe](after-effects/adobe-storage.json) and [Blood](after-effects/storage.json) used a newly written copy of the same input. The file hashes matched and both had zero of 109,416 pages resident immediately before launch. This cold-source check leaves application and operating system caches alone.

[![Process footprint measured across each export](after-effects/memory.svg)](after-effects/memory.csv)

The [per-second data](after-effects/memory.csv) gives the largest sampled process footprint in each elapsed second. An empty cell means the job had ended. The Adobe measurement includes [aerender and aerendercore](after-effects/adobe-metadata.json). The render core ran outside the launcher's ordinary child process tree. A measurement of the launcher alone would miss nearly all the memory. Rebuild the chart with [plot_memory.py](../plot_memory.py).

The [Blood process sample](after-effects/render.json) includes dedicated Media Encoder audio sessions and their descendants. Sampling can miss short-lived allocations, double-count shared pages and omit external services. System-wide memory and GPU usage were outside this measurement.

The [decoded comparison](after-effects/compare.json) and [independent Apple decoder](after-effects/apple-planes.json) found zero differences across all 223,948,800,000 Y, Cb and Cr values. The [coded-picture audit](after-effects/vcl.json) verified picture data, keyframes and display times. The [AAC audit](after-effects/aac.json) verified every packet including the final flush. MP4 metadata and some auxiliary video data differ. [FFmpeg audio](after-effects/decoded.json) matched sample for sample. Repeated [Apple audio reads](after-effects/applePCM.json) varied slightly even on the same Adobe file. Reads 0–3 are Adobe and 4–5 are Blood.

## Premiere Pro 27.0.1 and Blood 0.10

| Source and comparison | Adobe | Blood | Time ratio | Exact frames | Mean SSIM |
|---|---:|---:|---:|---:|---:|
| Existing master · Automatic | 258.69 s | 269.58 s | 0.96× | 18,000 | 1.000000 |
| Existing master · Fast cuts | 258.69 s | 52.09 s | 4.97× | 0 | 0.996078 |
| Existing master · Reuse original | 258.69 s | 26.21 s | 9.87× | 0 | 0.997161 |
| Cold source · Automatic | 277.58 s | 268.19 s | 1.04× | 18,000 | 1.000000 |
| Cold source · Fast cuts | 277.58 s | 52.17 s | 5.32× | 0 | 0.996354 |

The [existing-master control](premiere/Premiere%20baseline.json) ran inside Premiere. Blood used the saved project in a dedicated Media Encoder session. Both used a prepared 5.72 GB source, whose creation took 277.49 seconds. The Premiere footprint includes the open editor. The Blood footprint excludes it. For the cold runs we compared Media Encoder with Blood on separate new 1.79 GB source files at zero resident pages.

[Overview.csv](premiere/Overview.csv) contains raw timing, memory, bitrate and error measurements. [Benchmarks.json](premiere/Benchmarks.json) describes the tests, decoder checks and observed repeatability. Reuse preserves eligible original pictures, which differ from a new Adobe encode. Fast cuts also changes the decoded pictures. All five Blood runs matched the stored audio packets.

A separate [600-frame check](premiere/Adobe-repeat-frames.csv) used three Adobe renders of natural imagery, gradients and texture. Adobe repeated exactly on 548 frames. Automatic matched all 548, and matched at least one Adobe version on each remaining frame. Use [check-export](../../check-export) with your own controls to inspect per-frame variation, color and audio.

These are recorded observations on specific builds. Results depend on media, effects, hardware and settings. [Recreate the fixture](../README.md) before drawing conclusions about your own edits.
