// Run the command module against the subset of UXP it uses. This is not
// a substitute for Adobe's plug-in scan or a real export.
const assert = require("node:assert/strict");
const path = require("node:path"), fs = require("node:fs"), vm = require("node:vm");
const root = path.resolve(__dirname, "../adobe/Premiere");
const manifest = JSON.parse(fs.readFileSync(path.join(root, "manifest.json")));
let current = "001", ext = ".mp4", accepted = true, race = false, cancel = false, length = 18000;
let size = {width:3840, height:2160};
const seq = {name: "../A:B/音", getTimebase:async()=>8467200000,
    getEndTime:async()=>({ticks:String(8467200000*length)}),getFrameSize:async()=>size};
const inputs = [];
const base = path.join(root, "Presets");
const api = {
  premierepro: {
    Project:{getActiveProject:async()=>({path:"/user/Active.prproj",getActiveSequence:async()=>({...seq,guid:current})})},
    EncoderManager:{getExportFileExtension:async()=>ext, getManager:()=>({exportSequence:async(...args)=>{
      inputs.push(args); return accepted;
    }})},
    Constants:{ExportType:{IMMEDIATELY:101}}
  },
  uxp:{storage:{localFileSystem:{
    getPluginFolder:async()=>({getEntry:async name=>{
      assert.equal(name,"Presets");
      return {getEntry:async key=>({nativePath:path.join(base,key)})};
    }}),
    getFolder:async()=>{
      if(race) current="changed";
      if(cancel) return null;
      return {nativePath:"/Export path/",getEntries:async()=>[{name:"A B 音 • Blood Render.mp4"}]};
    }
  }}}
};
const m = {exports:{}};
vm.runInNewContext(fs.readFileSync(path.join(root,manifest.main),"utf8"),{module:m,require:id=>api[id]});
const commands = m.exports.commands;
(async()=>{
  assert.deepEqual(Object.keys(commands).sort(),manifest.entrypoints.map(e=>e.id).sort());
  for (const width of [3840,1920]) {
    size = {width, height: width===3840 ? 2160:1080};
    for (const [id,label] of Object.entries({nativeAuto:"Automatic",nativeRender:"Render",nativeMatch:"Match Cuts",nativeFast:"Fast Cuts",nativeOriginal:"Original Cuts",nativeLocal:"Fast Cuts Local",nativePicture:"Render Local"})) {
      await commands[id]();
      const [sequence,how,out,preset,full] = inputs.at(-1);
      assert.equal(sequence.guid,current);
      assert.equal(how,101);
      assert.equal(out,"/Export path/A B 音 • Blood "+label+(label==="Render"?" (2)":"")+".mp4");
      assert.equal(preset,path.join(base,"Blood "+label+(width===3840?" 76":" 15")+".epr"));
      assert.equal(full,true);
      const data=fs.readFileSync(preset,"utf8");
      assert.match(data,/<ExporterName>Blood Render H\.264<\/ExporterName>/);
      assert.match(data,/<DoAudio>true<\/DoAudio>/);
      const value = key=>data.split("<ParamIdentifier>"+key+"</ParamIdentifier>")[1].match(/<ParamValue>([^<]+)</)[1];
      assert.equal(value("BloodRateMbps"),String(width===3840?76:15));
      assert.equal(value("BloodVideoMode"),String(({nativeAuto:0,nativeRender:1,nativePicture:1,nativeMatch:2,nativeFast:3,nativeOriginal:6,nativeLocal:3})[id]));
      assert.ok(!/<ParamIdentifier>Blood(AutoAVC|FreshAVC|MatchAVC|RenderedAVC|SourceAVC|Constant)</.test(data));
      assert.equal(value("BloodAdobeAudio"),String(!label.endsWith("Local")));
    }
  }
  cancel=true;await commands.nativeRender();cancel=false;
  race=true;await assert.rejects(commands.nativeRender,/changed/);race=false;
  ext="mov";await assert.rejects(commands.nativeFast,/Install/);ext="mp4";
  size={width:641,height:480};await assert.rejects(commands.nativePicture,/even/);
  size={width:640,height:480};length=0;await assert.rejects(commands.nativeLocal,/whole/);
  assert.equal(inputs.length,14);
  length=60;accepted=false;await assert.rejects(commands.nativeMatch,/stopped/);
  accepted=true;
  const first=commands.nativeRender();await assert.rejects(commands.nativeRender,/finish/);await first;
  assert.equal(inputs.length,16);
  console.log("Seven direct UXP commands, fourteen bundled presets, cancellation, sequence changes, paths and failures passed in the mock host.");
})().catch(e=>{ console.error(e);process.exitCode=1;});
