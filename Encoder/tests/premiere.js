// Exercise the command in isolation. This does not test Adobe's plugin loader.
const assert = require("node:assert/strict");
const vm = require("node:vm");
const fs = require("node:fs");
const path = require("node:path");
const root = path.resolve(__dirname, "../adobe/Premiere");
const manifest = JSON.parse(fs.readFileSync(path.join(root, "manifest.json")));
const calls = [];
let target = null;
const mocks = {
  premierepro: { Project: { async getActiveProject() { return target; } } },
  uxp: { shell: { async openExternal(url, message) { calls.push([url, message]); return ""; } } }
};
const self = { exports: null };
vm.runInNewContext(fs.readFileSync(path.join(root, manifest.main), "utf8"), {
  module: self, require(id) { assert.ok(Object.hasOwn(mocks, id)); return mocks[id]; }
});
const run = self.exports.commands[manifest.entrypoints.find(e => e.id === "sendProject").id];
(async () => {
  await assert.rejects(run, /Save a local/);
  for (const p of ["relative.prproj", "/tmp/missing.mp4", "", "https://test.invalid/path.prproj"]) {
    target = {path:p};
    await assert.rejects(run, /Save a local/);
  }
  assert.equal(calls.length, 0);
  const name = "Rough cut … #9 & 50% + 音.prproj";
  target = { path: "/Projects/Do not send/" + name };
  await run();
  assert.equal(calls.length, 1);
  const u = new URL(calls[0][0]);
  assert.equal(u.host,"queue");
  assert.equal(u.protocol,manifest.requiredPermissions.launchProcess.schemes[0]+":");
  assert.deepEqual([...u.searchParams],[["project",name]]);
  assert.ok(!u.href.includes("Projects"));
  assert.match(calls[0][1],/saved project/);
  const fresh = self.exports.commands[manifest.entrypoints.find(e => e.id === "freshH264").id];
  await fresh();
  assert.equal(calls.length, 2);
  const cold = new URL(calls[1][0]);
  assert.equal(cold.host, "fresh");
  assert.deepEqual([...cold.searchParams],[["project",name]]);
  assert.ok(!cold.href.includes("Projects"));
  assert.match(calls[1][1], /76 Mbps/);
  const marked=self.exports.commands[manifest.entrypoints.find(e=>e.id==="freshMarked").id];
  const step=8467200000, at=i=>({ticks:String(i*step)});
  let first=12, last=92, total=18000, uid="A";
  target.getActiveSequence=async()=>({
    guid:((copy)=>({toString:()=>copy}))(uid),
    getTimebase:async()=>String(step), getZeroPoint:async()=>at(0),
    getInPoint:async()=>at(first), getOutPoint:async()=>at(last),
    getEndTime:async()=>at(total)
  });
  await marked();
  assert.equal(calls.length,3);
  const selection=new URL(calls[2][0]);
  assert.equal(selection.host,"marked");
  assert.deepEqual([...selection.searchParams],[["project",name],["first","12"],["end","92"],["total","18000"],["step",String(step)]]);
  assert.ok(!selection.href.includes("Projects"));
  assert.match(calls[2][1],/12 through 91/);
  first=92;await assert.rejects(marked,/Mark/);
  first=0;last=total;await assert.rejects(marked,/Mark/);
  first=11;last=90;
  const original=target.getActiveSequence;
  target.getActiveSequence=async()=>{uid+="a";return original();};
  await assert.rejects(marked,/sequence changed/);
  target.getActiveSequence=async()=>{const tick=++last;return {...await original(),getOutPoint:async()=>at(tick)}};
  await assert.rejects(marked,/range changed/);
  target.getActiveSequence=original;
  assert.equal(calls.length,3);
  mocks.uxp.shell.openExternal = async () => "User cancelled";
  await assert.rejects(marked,/User cancelled/);
  await assert.rejects(fresh,/User cancelled/);
  await assert.rejects(run,/User cancelled/);
  console.log("Premiere handoff checks passed (mock host)");
})().catch(e => { console.error(e); process.exitCode = 1; });
