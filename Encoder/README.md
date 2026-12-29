# Blood Encoder

See the [build and export guide](../README.md) and [measurements](../Benchmark/results/).

The Blood worker is built from [src](src/) and [native](native/). Match uses a hardware encode after the selected Rec.709 conversion. The CPU path uses the [included x264 fork](ThirdParty/x264/). The [native Adobe adapters](../Native/) launch the separate worker. The [SwiftUI app](Sources/BloodDesk/) stages a private exporter for saved Premiere projects.

After a full build from the repository root, use [script/build_and_run.sh](script/build_and_run.sh) for desktop development. Use `--package` to build without opening the app. Run the top-level [rebuild.sh](../rebuild.sh) again after changing the revision engine, native plug-ins or embedded worker.
