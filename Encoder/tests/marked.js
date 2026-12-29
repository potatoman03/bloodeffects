const assert = require("node:assert/strict");
const vm = require("node:vm");
const fs = require("node:fs");
const path = require("node:path");
const root = path.resolve(__dirname,"../adobe/Premiere");
const manifest = JSON.parse(fs.readFileSync(path.join(root,"manifest.json")));
const step = 8467200000;
const when = frame => ({ticks:String(frame*step)});
const seq = {
  getTimebase:async()=>String(step),getZeroPoint:async()=>when(0),
  getInPoint:async()=>when(13),getOutPoint:async()=>when(82),
  getEndTime:async()=>when(18000)
};
const exported=[],opened=[];
let response=true;
const folder = {nativePath:"/Folder/One",getEntries:async()=>[]};
const chosen = {nativePath:"/Local/Preset.epr",name:"Preset.epr"};
const picker = {getFileForOpening:async()=>chosen,getFolder:async()=>folder};
const api = {
  premierepro:{
    Project:{getActiveProject:async()=>({getActiveSequence:async()=>seq})},
    EncoderManager:{
      getExportFileExtension:async()=>".mp4",
      getManager:()=>({exportSequence:async(...args)=>{exported.push(args);return response;}})
    },
    Constants:{ExportType:{IMMEDIATELY:5}}
  },
  uxp:{storage:{localFileSystem:picker},shell:{openExternal:async(url)=>{opened.push(url);return "";}}}
};
const box = {exports:{}};
vm.runInNewContext(fs.readFileSync(path.join(root,manifest.main),"utf8"),{
  module:box,require:id=>api[id]
});
const run = box.exports.commands[manifest.entrypoints.find(e => e.id === "reviseMarked").id];
(async()=>{
  assert.equal(manifest.requiredPermissions.localFileSystem,"request");
  await run();
  assert.equal(exported.length,1);
  assert.equal(exported[0][0],seq);
  assert.equal(exported[0][1],5);
  assert.equal(exported[0][3],chosen.nativePath);
  assert.equal(exported[0][4],false);
  assert.ok(exported[0][2].startsWith("/Folder/One/Blood-Insert-"));
  assert.equal(opened.length,1);
  const url=new URL(opened[0]);
  assert.equal(url.host,"replace");
  assert.equal(url.searchParams.get("clip"),path.basename(exported[0][2]));
  assert.equal(url.searchParams.get("first"),"13");
  assert.equal(url.searchParams.get("end"),"82");
  assert.equal(url.searchParams.get("total"),"18000");
  assert.ok(!url.href.includes("Folder"));
  const check = async (owner,key,fn,expected) => {
    const old = owner[key];
    owner[key] = fn;
    if(expected)await assert.rejects(run,expected);
    else await run();
    owner[key]=old;
    assert.equal(opened.length,1);
    assert.equal(exported.length,1);
  };
  await check(seq,"getZeroPoint",async()=>when(12),/zero/);
  await check(seq,"getOutPoint",async()=>when(4),/changed/);
  await check(seq,"getInPoint",async()=>({ticks:"17"}),/complete/);
  await check(picker,"getFileForOpening",async()=>null);
  await check(picker,"getFolder",async()=>null);
  await check(api.premierepro.EncoderManager,"getExportFileExtension",async()=>"avi",/ProRes/);
  let n=0;
  await check(seq,"getOutPoint",async()=>when(82+n++),/changed/);
  response=false;
  await assert.rejects(run,/could not/);
  assert.equal(opened.length,1);
  console.log("Premiere marked-render command passed with a mock host, including cancellation and invalid ranges.");
})().catch(e=>{console.error(e);process.exitCode=1;});
