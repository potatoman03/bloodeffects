/* The first commands are a read-only project handoff. Premiere retains control of unsaved edits. A web page could
 * also invoke this scheme, so the receiving app always uses a file picker. */
const { Project, EncoderManager, Constants } = require("premierepro");
const { shell } = require("uxp");

async function sendProject() { return handoff(false); }
async function freshH264() { return handoff(true); }
async function freshMarked() { return handoff(true, true); }
async function handoff(fresh, selection) {
  const project = await Project.getActiveProject();
  const path = project && project.path;
  if (typeof path !== "string" || !path.startsWith("/") || !/\.prproj$/i.test(path)) {
    throw new Error("Save a local Premiere project on this Mac first.");
  }
  // Only the display name and optional frame count and clock go in the URL.
  // No directories or media locations. Read marks from the active sequence.
  let scope = "";
  let note = "";
  if (selection) {
    const sequence = await project.getActiveSequence();
    const chosen = await marks(sequence);
    // Adobe may return a new Guid wrapper for the same sequence.
    const current = await Project.getActiveProject();
    const active = current && await current.getActiveSequence();
    if (!active || current.path !== path || !active.guid || !sequence.guid ||
        active.guid.toString() !== sequence.guid.toString()) {
      throw new Error("The active project or sequence changed. Try again.");
    }
    const confirm = await marks(active);
    if (["first","end","total","step"].some(key => chosen[key] !== confirm[key])) {
      throw new Error("The selected range changed. Check the In and Out marks.");
    }
    scope = "&first=" + chosen.first + "&end=" + chosen.end + "&total=" + chosen.total + "&step=" + chosen.step;
    note = "Frames " + chosen.first + " through " + (chosen.end - 1) + " of the saved sequence. ";
  }
  const name = path.substring(path.lastIndexOf("/") + 1);
  const result = await shell.openExternal(
    "bloodencoder://" + (selection ? "marked" : fresh ? "fresh" : "queue") + "?project=" + encodeURIComponent(name) + scope,
    fresh ? note + "Choose the saved project for Match Premiere H.264 at 76 Mbps. Set the bitrate to the Adobe target and review the source before exporting." :
    "Choose the saved project in Blood Encoder. Save your latest edits first. No export starts automatically."
  );
  if (result) throw new Error(String(result));
}
// The replace command asks Premiere to render. The fresh command only reads
// marks. The range and a file name are
// suggestions only. Nothing can cause the desktop app to read a supplied path.
function frame(time, step) {
  const ticks = Number(time && time.ticks);
  if (!time || !Number.isSafeInteger(ticks) || ticks < 0 ||
      ticks % step || ticks / step > 100000000) {
    throw new Error("Mark the range on complete video frames.");
  }
  return ticks / step;
}
async function marks(sequence) {
  if (!sequence) throw new Error("Open a sequence with In and Out marks first.");
  const step = Number(await sequence.getTimebase());
  if (!Number.isSafeInteger(step) || step <= 0) throw new Error("Invalid sequence timebase.");
  const zero = frame(await sequence.getZeroPoint(), step);
  if (zero !== 0) throw new Error("Use a sequence starting at timecode zero.");
  const first = frame(await sequence.getInPoint(), step);
  const end = frame(await sequence.getOutPoint(), step);
  const total = frame(await sequence.getEndTime(), step);
  if (first >= end || end > total || end - first >= total) {
    throw new Error("Mark only the changed pictures. Include any effect tails.");
  }
  return { first, end, total, step };
}
async function reviseMarked() {
  const fs = require("uxp").storage.localFileSystem;
  const project = await Project.getActiveProject();
  const sequence = project && await project.getActiveSequence();
  const range = await marks(sequence);
  // Choose a local Adobe preset and an output folder. The only media created
  // by this command is the marked render, which belongs to the editor.
  const preset = await fs.getFileForOpening({ types: ["epr"], allowMultiple: false });
  if (!preset) return;
  if (!preset.nativePath || !preset.nativePath.startsWith("/") || !/\.epr$/i.test(preset.name)) {
    throw new Error("Choose a local Rec.709 match-source export preset.");
  }
  const ext = String(await EncoderManager.getExportFileExtension(sequence, preset.nativePath))
    .toLowerCase().replace(/^\./, "");
  if (!["mp4","mov","m4v"].includes(ext)) throw new Error("Choose an H.264, HEVC or ProRes 422 preset.");
  const folder = await fs.getFolder();
  if (!folder) return;
  if (!folder.nativePath || !folder.nativePath.startsWith("/")) throw new Error("Choose a local folder.");
  const suffix = Date.now() + "-" + Math.floor(Math.random() * 1e8);
  const name = "Blood-Insert-" + suffix + "." + ext;
  if ((await folder.getEntries()).some(entry => entry.name === name)) throw new Error("Duplicate output name. Try again.");
  const again = await marks(sequence);
  if (JSON.stringify(again) !== JSON.stringify(range)) throw new Error("The In/Out range changed. Start again.");
  const output = folder.nativePath.replace(/\/$/,"") + "/" + name;
  const manager = EncoderManager.getManager();
  const ok = await manager.exportSequence(sequence, Constants.ExportType.IMMEDIATELY,
      output, preset.nativePath, false);
  if (!ok) throw new Error("Premiere could not render the marked range.");
  const args = "clip=" + encodeURIComponent(name) + "&first=" + range.first + "&end=" + range.end + "&total=" + range.total;
  const result = await shell.openExternal("bloodencoder://replace?" + args,
    "When the render finishes, select the insert and the matching original master. Blood keeps the master's audio. Review the range before exporting.");
  if (result) throw new Error(String(result));
}
// Direct commands run the active sequence, including unsaved edits.
// They never ask the desktop app to resolve paths or export the project.
// Each uses a fixed, bundled preset for the native Blood Render H.264 format.
let inProgress = false;
async function activeSequence() {
  const project = await Project.getActiveProject();
  const seq = project && await project.getActiveSequence();
  if (!seq || !seq.guid) throw new Error("Open a Premiere sequence first.");
  const size = await seq.getFrameSize();
  if (!size || ![size.width, size.height].every(n => Number.isSafeInteger(n) && n >= 16 && n <= 8192 && n % 2 === 0)) {
    throw new Error("Use an even, square-pixel video frame.");
  }
  const step = Number(await seq.getTimebase());
  const total = Number((await seq.getEndTime()).ticks);
  if (!Number.isSafeInteger(step) || step < 1 || !Number.isSafeInteger(total) ||
      total < step || total % step || total / step > 100000000) {
    throw new Error("Use a sequence of whole video frames.");
  }
  const signature = JSON.stringify([project.path, seq.guid.toString(), size.width, size.height, step, total]);
  return { seq, signature, rate: Math.max(size.width, size.height) >= 3000 ? 76 : 15 };
}
async function renderSequence(kind) {
  if (inProgress) throw new Error("Let the current Blood export finish first.");
  inProgress = true;
  try {
    const fs = require("uxp").storage.localFileSystem;
    const {seq, signature, rate} = await activeSequence();
    const base = await fs.getPluginFolder();
    const group = await base.getEntry("Presets");
    const preset = await group.getEntry("Blood " + kind + " " + rate + ".epr");
    if (!preset || typeof preset.nativePath !== "string" || !preset.nativePath.startsWith("/")) {
      throw new Error("Install the complete Blood Encoder command folder on this Mac.");
    }
    const ext = String(await EncoderManager.getExportFileExtension(seq, preset.nativePath)).toLowerCase().replace(/^\./,"");
    if (ext !== "mp4") throw new Error("Install Blood Render H.264 and restart Premiere before exporting.");
    const folder = await fs.getFolder();
    if (!folder) return;
    if (typeof folder.nativePath !== "string" || !folder.nativePath.startsWith("/")) throw new Error("Choose a local folder.");
    const entries = new Set((await folder.getEntries()).map(e => e.name.normalize("NFD").toLowerCase()));
    let title = String(seq.name || "Sequence").replace(/[/\\:\x00-\x1f\x7f]/g, " ").trim().replace(/^\.+/, "").trim();
    // Limit Unicode characters without splitting a surrogate pair. Each
    // character may use four UTF-8 bytes on disk.
    title = Array.from(title).slice(0,38).join("") || "Sequence";
    const stem = title + " • Blood " + kind;
    let name = stem + ".mp4";
    for (let i = 2; entries.has(name.normalize("NFD").toLowerCase()); ++i) {
      name = stem + " (" + i + ").mp4";
    }
    const current = await activeSequence();
    if (current.signature !== signature) throw new Error("The active sequence or its duration changed. Try again.");
    const dest = folder.nativePath.replace(/\/$/, "") + "/" + name;
    const manager = EncoderManager.getManager();
    const ok = await manager.exportSequence(current.seq, Constants.ExportType.IMMEDIATELY, dest, preset.nativePath, true);
    if (!ok) throw new Error("Premiere stopped the export. Check that Blood Render H.264 is installed. Use Render with effects if the sequence has more than straight cuts.");
  } finally {
    inProgress = false;
  }
}
module.exports = { commands: { sendProject, reviseMarked, freshH264, freshMarked,
  nativeAuto: () => renderSequence("Automatic"),
  nativeRender: () => renderSequence("Render"),
  nativeMatch: () => renderSequence("Match Cuts"),
  nativeFast: () => renderSequence("Fast Cuts"),
  nativeOriginal: () => renderSequence("Original Cuts"),
  nativeLocal: () => renderSequence("Fast Cuts Local"),
  nativePicture: () => renderSequence("Render Local")
} };
