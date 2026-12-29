# x264 in Blood Encoder

The standalone command-line worker includes an 8-bit build of [VideoLAN x264](https://code.videolan.org/videolan/x264/-/tree/b35605ace3ddf7c1a5d67a2eb553f034aef41d55). The source revision is `b35605ace3ddf7c1a5d67a2eb553f034aef41d55`, build 165. See [authors](AUTHORS), the copyright notices in the individual files and [GNU GPL version 2](COPYING). The x264 source and the changes here are provided under its GPL terms. They come without warranty.

## Changes made on 28 December 2026

The new [blood_predict.h](encoder/blood_predict.h) adds a motion prediction test for progressive 8-bit 4:2:0 video on Apple silicon. The [slice encoder](encoder/encoder.c) calls the test on eligible P slices.

On an interior macroblock, both spatial neighbours must use the first reference picture and agree on the same full-sample motion for luma and chroma. In that case the decoder's skip prediction is known. The encoder compares it with the actual new input using Arm vector instructions. A quantizer-dependent limit bounds the squared error. Additional checks bound the largest single-pixel excursion and the average shift of each component. When the block passes, the encoder writes a standard P-skip decision and reconstructs the predicted block and its neighbour state. On the first ordinary macroblock after such a run, the encoder reloads the left edge from the reconstructed picture. All other blocks take the usual x264 path.

This is a lossy rate and distortion decision. It can change the reconstructed pixels, bitrate and following motion predictions. The encoder reads each new frame and builds fresh reference pictures within the export. It needs no output from another job.

## Additional changes for 0.8

These changes were made on 28–29 December 2026 for the separate Blood worker. They change its private x264 structures and are incompatible with an unmodified library. Rebuild the library and caller together.

- [x264.h](x264.h) adds delivery settings, a caller-owned packet callback and a per-picture transform. [Frame storage](common/frame.h) and [input validation](common/frame.c) support a borrowed NV12 view when delay, lookahead, filtering, geometry, lifetime and alignment allow it. The owner keeps the input readable until the encode returns. An ordinary copy remains available for incompatible layouts.
- [Block loading](common/macroblock.c) and [motion compensation support](common/mc.c) handle the frame layout. Eligible blocks read flipped, rotated or desaturated pixels as needed instead of materializing another full-size picture.
- [Rate estimation](encoder/blood_rate.h), [slice analysis](encoder/slicetype.c) and [rate control](encoder/ratecontrol.c) use a reduced image and bounded motion search for the low-delay delivery configuration. They also change initial quantizer selection. [Macroblock analysis](encoder/analyse.c) and [skip prediction](encoder/blood_predict.h) check predicted motion and reconstruction error. These are lossy decisions. They can affect detail, especially at cuts or on noisy footage.
- [Parameter sets](encoder/set.c) can signal Main profile with compatible frame-number and picture-order fields for eligible CAVLC sessions. [Encoder output](encoder/encoder.c) can reserve storage in the caller’s output packet. The caller checks the headers again before joining groups from separate engines.

## Changes for 0.10 on 29 December 2026

The 8-bit AArch64 path in [quant.c](common/quant.c) now collects 15- and 16-coefficient CAVLC runs in two vector lookups. [blood_levels.h](common/blood_levels.h) and the [selection table](common/blood_select.h) use NEON instructions to produce the original descending coefficient list, mask and last index. The included [generator](common/blood_select.py) reproduces the table. All other architectures and bit depths retain their original routines. [The scalar comparison](../../tests/levels.c) exercises every mask with sixteen value patterns each. These files are provided under GPL version 2 or later.

## Rebuilding

From the [Encoder directory](../../) on Apple silicon, run `bash build_avc.sh` with the Xcode command line tools installed. It configures the sources in this directory and builds the local static library under `build/avc`. No global codec installation is changed. Run `bash build.sh test` to compile the Blood and native worker, or run [rebuild.sh](../../../rebuild.sh) from the release root for the app. The build also requires the Blood compiler and the separate Homebrew FFmpeg installation described in [the worker guide](../../README.md).

The two SDK adapters invoke the worker as a separate process. Adobe SDK files are excluded. The Apple frameworks and Homebrew libraries are supplied by the local machine.

## Checking reconstructed pictures

After building the static library, run `bash tests/codec_reconstruction.sh` in the Encoder directory. It builds a separate test driver. It reads the encoder’s own reconstructed pictures, decodes the resulting AVC stream independently through FFmpeg and compares per-plane CRCs for every frame. Cases include odd macroblock boundaries, scrolling edges, dense noise and two 4K rates. This checks agreement between encoder and decoder. The quality measurements against the original footage are separate.
