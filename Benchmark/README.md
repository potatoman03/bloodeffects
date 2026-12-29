# Recreate the 4K exports

The fixture is original synthetic video. It has four moving texture fields, a frame ID, a step ramp and a pair of short timing signals every second. The edit uses five 120-second sections in the order 2, 1, 4, 3, 5. These helpers are for this fixture. They do not analyze arbitrary production footage.

Use a new local scratch directory and keep enough free space for the source, output, temporary files and Adobe caches. A ten-minute run at 76 Mbps produces about 5.7 GB, and the cold test creates a separate input too. Run the commands below from **Benchmark** on the test Mac. The helpers use Apple command-line tools, Python 3.11 or newer with NumPy and FFmpeg 8 on PATH.

~~~sh
trial="$(mktemp -d)"
bash source.sh "$trial/texture.mp4" 600
python3 -B timeline.py "$trial/texture.mp4"
printf '%s\n' "$trial"
~~~

## After Effects

In After Effects 2027, start with an empty 8 bpc project with no color conversion. Use **File → Scripts → Run Script File…** to run **BloodUHD.jsx** from the scratch directory. This creates **BloodUHD.aep** and one Render Queue item. Check for 3840 × 2160 at 30 fps and a full 600-second work area. The five sections play in order 2, 1, 4, 3, 5.

Select Adobe's H.264, 15 Mbps output template with 48 kHz stereo AAC at 192 kbps. Use Best Settings and full resolution. Render two independent reference files to new paths. Save and quit After Effects. Quit Media Encoder. Open the saved composition in Blood Encoder and approve just **texture.mp4**. Set H.264, Match After Effects, 15 Mbps and Adobe AAC. Use a new output file. The [recorded run](results/after-effects/run.json) also used a new source with zero resident pages. The commands here recreate the edit without flushing the macOS cache.

After building the workers, run this from the repository root and substitute your local filenames.

~~~sh
./check-export adobe.mp4 blood.mp4 --repeat adobe-second.mp4 --report comparison.json
~~~

## Premiere Pro

Import **BloodStereo.xml** into a new Premiere project and save it as **BloodStereo.prproj** next to **texture.mp4**. Keep the single sequence at the project root. Verify the media is online. Export the entire timeline from Adobe twice using consistent 4K30 Rec.709 H.264 hardware VBR settings at a 76 Mbps target and stereo 48 kHz AAC at 320 kbps. Retain both controls. The exact output may vary with hardware, software and import settings.

For the cold test, save Premiere and quit Media Encoder. The following commands create new directories and run the packaged exporter. Build the [desktop app](../README.md#app-and-host-adapters) first. The original project is read-only. Media links are adjusted in a disposable copy of this generated single-source project.

~~~sh
python3 -B cold.py "$trial/BloodStereo.prproj" "$trial/texture.mp4" "$trial/automatic" --mode auto
python3 -B cold.py "$trial/BloodStereo.prproj" "$trial/texture.mp4" "$trial/fast" --mode fast
python3 -B audit.py "$trial/automatic/Export.mp4"
python3 -B audit.py "$trial/fast/Export.mp4"
~~~

Each **Report.json** includes input residency, export timing and the job’s sampled memory estimate. The source is deliberately written to a separate inode with uncached I/O. The tool checks that no source pages are resident immediately before starting. It leaves the prepared inputs and outputs in the requested directory. The trial excludes source creation and checks performed after the exporter returns. The timer covers the helper. Measure Adobe separately and use consistent start and end points when making speed claims.

For a preparation-only test, add **--prepare-only** and use a fresh directory. This skips Adobe. The setup does not change system settings or purge caches. Reuse requires a separate, fully tagged, independently decodable Rec.709 master. The 24 Mbps source used here lacks complete color tags. Making such a master solely for reuse has its own cost.

For quality, use the app’s Compare window with both independent Adobe files. The frame ID audit tests the edited timeline. The viewer’s pixel checks compare matched display times and include all active luma and chroma values. A matching stream can have different MP4 headers.
