// Pulls the parts of web/index.html this suite exercises out as a module: the
// C↔F setpoint table, the slider reconfiguration that runs on every unit
// change, the °C/°F button handler, and the state-frame merge. The firmware
// ships one gzipped HTML blob, so none of this can live in its own file; the
// markers are what make it testable anyway. If a marker ever disappears this
// throws, which is the point.
//
// The evaluated text is a fixed slice of a tracked file in this repo, read at
// test time — it is never network, argv or user input. It still goes through
// vm rather than eval/new Function so it cannot reach into this module's
// scope, and the wrapper keeps its declarations off the global object.
//
// runInThisContext, not runInNewContext: a fresh context is a fresh realm with
// its own Array.prototype, and assert.deepStrictEqual compares prototypes — so
// cross-realm arrays fail as "same structure but not reference-equal" even when
// every value matches.
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const HTML = path.join(__dirname, '..', '..', 'web', 'index.html');
const src = fs.readFileSync(HTML, 'utf8');

function block(name) {
  const start = `// ── ${name}:start`;
  const end = `// ── ${name}:end`;
  const a = src.indexOf(start);
  const b = src.indexOf(end);
  if (a < 0 || b < 0) throw new Error(`${name} markers missing from web/index.html`);
  if (b < a) throw new Error(`${name} markers out of order in web/index.html`);
  return src.slice(a + start.length, b);
}

// The shipped <input type="range"> attributes, so the suite starts the sliders
// exactly where a freshly loaded page does instead of at invented numbers.
function sliderAttrs(id) {
  const tag = new RegExp(`<input[^>]*\\bid="${id}"[^>]*>`).exec(src);
  if (!tag) throw new Error(`no <input id="${id}"> in web/index.html`);
  const attr = (n) => {
    const m = new RegExp(`\\b${n}="([^"]*)"`).exec(tag[0]);
    if (!m) throw new Error(`<input id="${id}"> has no ${n}`);
    return m[1];
  };
  return { min: attr('min'), max: attr('max'), step: attr('step'), value: attr('value') };
}

const DEFAULTS = {
  target: sliderAttrs('tempSlider'),
  heat: sliderAttrs('heatSlider'),
  cool: sliderAttrs('coolSlider')
};

// A range input keeps min/max/step/value as strings. Units affect labels only;
// positions and selectedC stay in Celsius. Browser clamping is outside this
// fixture; the range and reachable endpoint cases use valid canonical values.
function makeInput(a) {
  const el = {};
  ['min', 'max', 'step', 'value'].forEach(function (p) {
    let v = String(a[p]);
    Object.defineProperty(el, p, {
      get: function () { return v; },
      set: function (x) { v = String(x); },
      enumerable: true
    });
  });
  return el;
}

// One wrapper per instance so each case gets its own sliders and unit.
const factory = vm.runInThisContext(
  '(function(makeInput,defaults){return function(unit){\n' +
  '  var tempUnit=unit;\n' +
  '  var tempSlider=makeInput(defaults.target);\n' +
  '  var heatSlider=makeInput(defaults.heat);\n' +
  '  var coolSlider=makeInput(defaults.cool);\n' +
  '  var state={},lastCmdTime=0,sent=[],window={};\n' +
  '  function paintTempSlider(){}\n' +      // canvas fill, nothing to assert on
  '  function setActive(){}\n' +
  '  function renderDual(){}\n' +
  '  function send(m){sent.push(m);return true}\n' +
  block('temp-unit') + '\n' +
  block('slider-units') + '\n' +
  block('unit-tap') + '\n' +
  '  return {target:tempSlider,heat:heatSlider,cool:coolSlider,\n' +
  '    unit:function(){return tempUnit},\n' +
  '    cmdArmed:function(){return lastCmdTime!==0},\n' +
  '    sent:sent,\n' +
  '    configureSliders:configureSliders,\n' +
  '    cToFTable:cToFTable,fToCTable:fToCTable,label:setpointF,\n' +
  '    setState:function(s){state=s;configureSliders()},\n' +
  '    tap:function(u){window.setTempUnit({getAttribute:function(){return u}})}};\n' +
  '};})',
  { filename: 'web/index.html#temp-unit' }
)(makeInput, DEFAULTS);

const mergeState = vm.runInThisContext(
  '(function(){' + block('state-merge') + '\nreturn mergeState;})',
  { filename: 'web/index.html#state-merge' }
)();

// The Room Sensor writes, with their optimistic repaint stubbed out: what
// matters here is what reaches the wire when lastState is short a field.
const roomFactory = vm.runInThisContext(
  '(function(){return function(st){\n' +
  '  var lastState=st,sent=[],toasts=[];\n' +
  '  function renderRoomCard(){}\n' +
  '  function showToast(t){toasts.push(t)}\n' +
  '  function send(m){sent.push(m);return true}\n' +
  '  var window={};\n' +
  block('room-writes') + '\n' +
  '  return {sent:sent,toasts:toasts,state:function(){return lastState},\n' +
  '    setRoomMode:window.setRoomMode,selectRoomSingle:window.selectRoomSingle,\n' +
  '    toggleRoomMember:window.toggleRoomMember};\n' +
  '};})',
  { filename: 'web/index.html#room-writes' }
)();

// The Room Sensor card's read side: the model roomSensors() builds from a
// state push and the hero/banner/summary renderers. DOM access is one `$`
// lookup per element, so a bag of plain objects stands in for the document;
// fmtReadingTemp/fmtAgo live outside the block and are stubbed to something
// assertable rather than re-implemented.
const roomRenderFactory = vm.runInThisContext(
  '(function(){return function(){\n' +
  '  var tempUnit="F";\n' +
  '  function fmtReadingTemp(c){return c==null?"--":String(c)}\n' +
  '  function fmtAgo(sec){return (sec<60?sec+"s":sec<3600?Math.floor(sec/60)+"m":Math.floor(sec/3600)+"h")+" ago"}\n' +
  '  var els={};\n' +
  '  function $(id){if(!els[id])els[id]={textContent:"",className:"",innerHTML:"",style:{},\n' +
  '    _a:{},setAttribute:function(k,v){this._a[k]=v},getAttribute:function(k){return this._a[k]}};\n' +
  '    return els[id]}\n' +
  block('room-model') + '\n' +
  '  return {els:els,roomSensors:roomSensors,roomRowView:roomRowView,builtinNote:builtinNote,bleOffCaution:bleOffCaution,nextOffsetTenths:nextOffsetTenths,\n' +
  '    renderRoomHero:renderRoomHero,renderRoomBanner:renderRoomBanner,\n' +
  '    renderRoomSummary:renderRoomSummary,pumpRoom:pumpRoom,\n' +
  '    tempSourceView:tempSourceView,MEMBER_LINK:MEMBER_LINK};\n' +
  '};})',
  { filename: 'web/index.html#room-model' }
)();

// Real settings/import code with DOM, transport and toast boundaries only.
const rangeFactory = vm.runInThisContext(
  '(function(){return function(){\n' +
  'var els={},sent=[],toasts=[],settingsDirty=true,lastState=null,window={},exported=null,RUNNING_FW_VER="test",tempUnit="C";\n' +
  'function $(id){if(!els[id])els[id]={value:"",textContent:"",hidden:false,style:{},classList:{toggle:function(){}},setAttribute:function(k,v){this[k]=v},querySelector:function(){return null},appendChild:function(){}};return els[id]}\n' +
  'function setpointF(c){return Math.round(c*9/5+32)}\n' +   // ftabId 0: linear; the table is the temp-unit suite's job
  'var document={body:{appendChild:function(){}},createElement:function(){return {click:function(){},remove:function(){}}}};\n' +
  'function Blob(parts){this.parts=parts}\n' +
  'var URL={createObjectURL:function(blob){exported=JSON.parse(blob.parts[0]);return "blob:test"},revokeObjectURL:function(){}};\n' +
  'var timers=[],online=true;\n' +
  'function setTimeout(f){timers.push(f)}\n' +
  'function showToast(t){toasts.push(t)}\n' +
  'function send(m){if(!online)return false;sent.push(m);return true}\n' +
  'function ensureConnected(){return true}\n' +
  'function fmtTemp(c){return c==null?"--":String(c)}\n' +
  block('range-settings') + '\n' +
  src.slice(src.indexOf('  window.exportSettings=function'),src.indexOf('  window.importSettings=function')) + '\n' +
  src.slice(src.indexOf('  window.importSettings=function'),src.indexOf('  // Destructive commands need')) + '\n' +
  'return {sent:sent,toasts:toasts,els:els,submit:submitCheckedConfig,ack:onRangeResult,render:renderRangeSettings,\n' +
  'addEdits:addRangeEdits,export:exportRangeSettings,import:window.importSettings,\n' +
  'view:rangeView,pick:pickRange,nudge:nudgeRange,next:nextBound,unit:function(u){tempUnit=u},\n' +
  'setCap:setCap,caps:getCapMask,applyCaps:applyCapMask,advertised:advertisedRange,\n' +
  'dirty:function(){return settingsDirty},pending:function(){return rangePending},\n' +
  'offline:function(){online=false},fireTimers:function(){timers.splice(0).forEach(function(f){f()})},\n' +
  'editDevice:markDeviceEdited,exportFile:function(st){lastState=st;window.exportSettings();return exported},\n' +
  'pickAutoSingle:pickAutoSingle,openPage:function(k){openMode=k;renderModePage()}};\n' +
  '};})', { filename:'web/index.html#range-settings' }
)();

const probe = factory('C');
for (const name of ['configureSliders', 'cToFTable', 'fToCTable', 'tap']) {
  if (typeof probe[name] !== 'function')
    throw new Error(`extracted blocks do not define ${name}()`);
}
const roomProbe = roomFactory({});
for (const name of ['setRoomMode', 'selectRoomSingle', 'toggleRoomMember']) {
  if (typeof roomProbe[name] !== 'function')
    throw new Error(`room-writes block does not define ${name}()`);
}
if (typeof mergeState !== 'function')
  throw new Error('state-merge block does not define mergeState()');
const renderProbe = roomRenderFactory();
for (const name of ['roomSensors', 'roomRowView', 'builtinNote', 'bleOffCaution', 'renderRoomHero', 'renderRoomBanner',
                    'renderRoomSummary', 'pumpRoom', 'tempSourceView']) {
  if (typeof renderProbe[name] !== 'function')
    throw new Error(`room-model block does not define ${name}()`);
}

// The Add Sensor control's view for a state push: button label/state and the
// elapsed-time status line, as one pure function.
const bleScanView = vm.runInThisContext(
  '(function(){' + block('ble-scan-view') + '\nreturn bleScanView;})',
  { filename: 'web/index.html#ble-scan-view' }
)();
if (typeof bleScanView !== 'function')
  throw new Error('ble-scan-view block does not define bleScanView()');

// Which Auto control the Climate card shows, its headline, and whether a saved
// setting still waits for a restart, as pure functions of a state frame.
const autoViewBlock = vm.runInThisContext(
  '(function(){' + block('auto-view') + '\nreturn {autoView:autoView,singleHeadline:singleHeadline,restartPending:restartPending};})',
  { filename: 'web/index.html#auto-view' }
)();

// Monotonic stateRev + per-key pending-ack holds with injectable clock.
const stateSyncFactory = vm.runInThisContext(
  '(function(){return function(nowFn){\n' +
  '  var Date={now:nowFn||function(){return 1000}};\n' +
  block('state-sync') + '\n' +
  '  return {accept:acceptStateRev,noteWrite:notePendingWrite,hold:holdKey,held:keyHeld,reset:resetStateSync};\n' +
  '};})',
  { filename: 'web/index.html#state-sync' }
)();

module.exports = { newUi: factory, newRanges: rangeFactory, newRoom: roomFactory, newRoomRender: roomRenderFactory, mergeState, bleScanView, DEFAULTS,
  newStateSync: stateSyncFactory,
  autoView: autoViewBlock.autoView, singleHeadline: autoViewBlock.singleHeadline, restartPending: autoViewBlock.restartPending };
