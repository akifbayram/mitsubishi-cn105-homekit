const assert = require('assert');
const { newUi, newRoom, mergeState, DEFAULTS } = require('./extract.js');

let checks = 0;
function snap(ui) {
  return {
    target: { min: ui.target.min, max: ui.target.max, step: ui.target.step, value: ui.target.value },
    heat: { min: ui.heat.min, max: ui.heat.max, step: ui.heat.step, value: ui.heat.value },
    cool: { min: ui.cool.min, max: ui.cool.max, step: ui.cool.step, value: ui.cool.value }
  };
}
function same(a, b, msg) { assert.deepStrictEqual(a, b, msg); checks++; }
// Device card and mode-page nav bar: is each Save button resting?
const saveIdle = (ui) => ['settingsSaveBtn', 'mpSave'].map((id) => ui.els[id] && ui.els[id].disabled);

// Units change labels while every slider position stays in canonical Celsius.
same(DEFAULTS.target.min, '16', 'the page starts in Celsius');
{
  const ui = newUi('C');
  const before = snap(ui);
  ui.tap('C');
  same(snap(ui), before, 'active unit tap changes nothing');
  same(ui.sent, [], 'active unit tap sends nothing');
  ui.tap('F');
  same(snap(ui), before, 'F labels do not move canonical positions');
  assert.strictEqual(ui.label(22),71,'native table labels remain compatible');
  ui.configureSliders();
  ui.configureSliders();
  ui.tap('F');
  same(snap(ui),before,'repeated updates preserve all positions');
  same(ui.sent,[{cmd:'config',tempUnit:'F'}],'only changed unit is persisted');
}
{
  const ui = newUi('C');
  const ranges={ftabId:0,heat:{min:10,max:31,step:0.5},cool:{min:18,max:30,step:1},auto:{min:10,max:31,step:0.5}};
  ui.setState({mode:'heat',setpointRanges:ranges});
  for (const c of [10,30.5,31]) {
    ui.target.value=c;ui.heat.value=c;ui.cool.value=c;
    for(let i=0;i<12;i++) {ui.tap('F');ui.configureSliders();ui.tap('C');}
    same([ui.target.selectedC,ui.heat.selectedC,ui.cool.selectedC],[c,c,c],'extended endpoint survives repeated switches');
  }
  assert.strictEqual(ui.label(10),50,'extended profiles use linear conversion');
  same([ui.target.min,ui.target.max,ui.target.step],['10','31','0.5'],'custom min does not rely on 61 F');
  ui.setState({mode:'dry',setpointRanges:ranges});
  same([ui.target.min,ui.target.max,ui.target.step],['18','30','1'],'Dry target uses Cool/Dry range');
  same([ui.heat.min,ui.cool.max],['10','31'],'band controls retain Auto range');
  ranges.heat={min:22.5,max:23,step:0.5};
  ui.setState({mode:'heat',setpointRanges:ranges});
  ui.tap('F');
  ui.target.value=22.5;ui.configureSliders();
  assert.strictEqual(ui.target.selectedC,22.5);
  ui.target.value=23;ui.configureSliders();
  assert.strictEqual(ui.target.selectedC,23);
  ranges.ftabId=1;
  assert.strictEqual(ui.label(10),50,'physical readback outside a native profile must not be clamped');
  ranges.ftabId=0;
  same([ui.label(22.5),ui.label(23)],[73,73],'shared F labels keep distinct canonical endpoints');
}
{
  const {newRanges}=require('./extract.js');
  const climate=newRanges();
  climate.ack({ok:false,code:'outside_range',msg:'Temperature is outside the selected range'});
  same(climate.toasts,['Temperature is outside the selected range'],'ordinary climate rejection remains visible');
  const ui=newRanges();
  ui.submit({cmd:'config',rangeHeatSource:'manual',rangeHeatMin:10,rangeHeatMax:31},'Saved');
  same(ui.toasts,[],'sending does not claim persistence');
  same(ui.els.settingsSaveStatus.textContent,'Saving…','progress shows under the Device Save');
  same(saveIdle(ui),[true,true],'every Save rests while a save is in flight');
  ui.submit({cmd:'config',rangeHeatSource:'manual',rangeHeatMin:11,rangeHeatMax:31},'Latest saved');
  ui.ack({requestId:1,ok:true});
  assert.strictEqual(ui.dirty(),true,'late ack cannot approve newer submission');
  same(ui.toasts,[],'out of order ack shows no success');
  ui.editDevice();
  ui.ack({requestId:2,ok:true});
  assert.strictEqual(ui.dirty(),true,'matching ack cannot approve edits made after sending');
  same(ui.toasts,[],'newer unsaved edit remains visible');
  same(saveIdle(ui),[false,false],'unsaved edits light every Save up');
  ui.submit({cmd:'config'},'Latest saved');
  ui.ack({requestId:3,ok:false,code:'storage_failed',msg:'Could not save settings'});
  assert.strictEqual(ui.dirty(),true,'storage failure preserves edits');
  same(saveIdle(ui),[false,false],'a failed save leaves Save lit');
  ui.submit({cmd:'config'},'Latest saved');
  ui.ack({requestId:4,ok:true});
  assert.strictEqual(ui.dirty(),false,'matching ack confirms the current edit');
  same(saveIdle(ui),[true,true],'nothing left to save, so Save rests');
  assert.strictEqual(ui.toasts[ui.toasts.length-1],'Latest saved');
}
// The mode page has no status line, so a save that fails before any reply must toast.
{
  const {newRanges}=require('./extract.js');
  const offline=newRanges();
  offline.offline();
  offline.submit({cmd:'config'},'Settings saved');
  same(offline.toasts,['Not connected — not saved'],'an unsendable save says so wherever Save was pressed');
  const silent=newRanges();
  silent.editDevice();
  silent.submit({cmd:'config'},'Settings saved');
  silent.fireTimers();
  same(silent.toasts,['Save not confirmed. Reconnect and try again.'],'an unconfirmed save says so too');
  same(saveIdle(silent),[false,false],'and Save lights up again to retry');
}

// The Modes page offers Heat Pump Limits or Custom Limits. A mode still on the compatibility
// range reads as Custom 16–30.5 but stays compatibility until a bound changes:
// a real manual 16–30.5 is off-grid on whole-degree units.
const limits=(v)=>({custom:v.custom,min:v.min,max:v.max});
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:{min:10,max:28,source:'fresh'}},
    cool:{min:18,max:29,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:18,max:29,source:'fresh'}},
    auto:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:null}};
  ui.render({setpointRanges:ranges});
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'unrelated saves leave every mode untouched');
  same(limits(ui.view('Heat')),{custom:true,min:16,max:30.5},'compatibility reads as Custom 16–30.5');
  ui.pick('Heat',false);
  same(limits(ui.view('Heat')),{custom:false,min:10,max:28},'Heat Pump Limits previews what the unit reports');
  same(ui.addEdits({cmd:'config'}),{cmd:'config',rangeHeatSource:'automatic'},'Heat Pump Limits replaces compatibility');
  ui.pick('Heat',true);
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'Custom again restores compatibility untouched');
  ui.nudge('Heat','min',1);
  ui.render({setpointRanges:ranges});
  same(ui.addEdits({cmd:'config'}),{cmd:'config',rangeHeatSource:'manual',rangeHeatMin:16.5,rangeHeatMax:30.5},'a bound change makes it a real custom range that survives refresh');
  same(ui.next('Heat','min',-1),16,'the low bound steps back down');
  const out={};ui.export({setpointRanges:ranges},out);
  same(out,{rangeHeatSource:'compatibility',rangeCoolSource:'automatic',rangeAutoSource:'compatibility'},'backup contains selections without detection cache');
  const previous={setpointRanges:ranges};
  assert.strictEqual(mergeState(previous,{trunc:true,power:true}).setpointRanges,ranges,'partial pushes retain complete preferences');
}

// Custom returns to the saved custom range, otherwise starts from the unit's.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:18,max:26,step:0.5,selection:'manual',manualMin:18,manualMax:26,reference:{min:10,max:28,source:'fresh'}},
    cool:{min:19,max:30,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:19,max:30,source:'fresh'}},
    auto:{min:19,max:28,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:19,max:28,source:'fresh'}}};
  ui.render({setpointRanges:ranges});
  ui.pick('Heat',false);ui.pick('Heat',true);
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'Heat Pump Limits then Custom restores the saved custom range');
  ui.pick('Cool',true);
  same(ui.addEdits({cmd:'config'}),{cmd:'config',rangeCoolSource:'manual',rangeCoolMin:19,rangeCoolMax:30},'a first custom range starts from the heat pump limits');
  ui.nudge('Heat','min',-1);ui.nudge('Heat','min',-1);
  same(limits(ui.view('Heat')),{custom:true,min:17,max:26},'each press moves one half degree');
}

// Steps follow the unit's grid. Compatibility always reports 0.5, so it borrows
// the grid from a mode that reports one.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:null},
    cool:{min:16,max:30,step:1,selection:'automatic',manualMin:0,manualMax:0,reference:null},
    auto:{min:20,max:25,step:1,selection:'manual',manualMin:20,manualMax:25,reference:null}};
  ui.render({setpointRanges:ranges});
  ui.nudge('Heat','max',-1);
  same(ui.addEdits({cmd:'config'}),{cmd:'config',rangeHeatSource:'manual',rangeHeatMin:16,rangeHeatMax:30},'whole-degree units snap 30.5 to 30 in one press');
  same(ui.next('Heat','min',-1),null,'whole-degree custom ranges stop at 16');
  ui.nudge('Auto','min',1);ui.nudge('Auto','min',1);ui.nudge('Auto','min',1);
  same(limits(ui.view('Auto')),{custom:true,min:23,max:25},'Auto low climbs to 2 degrees under high');
  same(ui.next('Auto','min',1),null,'Auto keeps its 2 degree gap');
}

// Fahrenheit: a press always changes the displayed whole degree.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:17.5,max:26,step:0.5,selection:'manual',manualMin:17.5,manualMax:26,reference:null},
    cool:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:null},
    auto:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:null}};
  ui.render({setpointRanges:ranges});
  ui.unit('F');
  same(ui.next('Heat','min',1),18.5,'64 °F at 17.5 and 18 °C, so the next press lands on 65 °F');
  same(ui.next('Heat','min',-1),17,'down from 64 °F lands on 63 °F');
}

// Every upgraded install starts with all three modes on compatibility, which always
// reports 0.5, so there is no grid to borrow: step whole degrees from 16, valid on
// both encodings, rather than send a half degree a Legacy unit rejects.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const compat={min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:null};
  ui.render({setpointRanges:{heat:{...compat},cool:{...compat},auto:{...compat}}});
  same(ui.next('Heat','min',-1),null,'no grid known: Low stops at 16');
  ui.nudge('Heat','min',1);
  same(ui.addEdits({cmd:'config'}),{cmd:'config',rangeHeatSource:'manual',rangeHeatMin:17,rangeHeatMax:30},'no grid known: whole degrees, 30.5 snapped to 30');
}

// No mask before the first state push: the Available switch must not invent one,
// or Save would send a single-mode mask and switch every other mode off.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  same(ui.setCap('heat',false),false,'no mask yet, nothing changes');
  same(ui.caps(),null,'and nothing would be sent');
}

// Save lights only while something differs from what the device holds.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:16,max:30.5,step:0.5,selection:'compatibility',manualMin:0,manualMax:0,reference:{min:10,max:28,source:'fresh'}},
    cool:{min:19,max:30,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:19,max:30,source:'fresh'}},
    auto:{min:19,max:28,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:19,max:28,source:'fresh'}}};
  ui.render({setpointRanges:ranges});
  ui.applyCaps(31);
  same(saveIdle(ui),[true,true],'nothing changed: Save rests');
  ui.setCap('fan',false);
  same(saveIdle(ui),[false,false],'a mode switched off lights Save');
  ui.setCap('fan',true);
  same(saveIdle(ui),[true,true],'switching it back on leaves nothing to save');
  ui.pick('Heat',false);
  same(saveIdle(ui),[false,false],'a different range choice lights Save');
  ui.pick('Heat',true);
  same(saveIdle(ui),[true,true],'returning to the saved choice leaves nothing to save');
  ui.editDevice();
  same(saveIdle(ui),[false,false],'a Device card edit lights Save');
}

// One mode mask behind the list, with mode_mask_sanitize()'s rules mirrored.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  ui.applyCaps(31);
  ui.setCap('heat',false);
  same(ui.caps(),2|4|8,'turning Heat off turns Auto off too');
  same(ui.toasts.length,1,'and says so');
  ui.setCap('auto',true);
  same(ui.caps(),2|4|8,'Auto cannot turn on without Heat and Cool');
  ui.setCap('cool',false);ui.setCap('dry',false);ui.setCap('fan',false);
  same(ui.caps(),8,'the last real mode stays on');
  ui.setCap('heat',true);ui.setCap('cool',true);ui.setCap('auto',true);
  same(ui.caps(),1|2|8|16,'Auto turns back on once Heat and Cool are on');
}

// Home app and Link get one range: the union over the enabled modes.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const ranges={heat:{min:10,max:28,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:10,max:28,source:'fresh'}},
    cool:{min:16,max:30.5,step:0.5,selection:'manual',manualMin:16,manualMax:30.5,reference:{min:19,max:30,source:'fresh'}},
    auto:{min:19,max:28,step:0.5,selection:'automatic',manualMin:0,manualMax:0,reference:{min:19,max:28,source:'fresh'}}};
  ui.render({setpointRanges:ranges});
  ui.applyCaps(31);
  same(ui.advertised(),{min:10,max:30.5},'spans every enabled mode');
  ui.setCap('heat',false);
  same(ui.advertised(),{min:16,max:30.5},'a disabled mode drops out');
  ui.setCap('cool',false);
  same(ui.advertised(),{min:16,max:30.5},'Dry keeps the shared Cool range in use');
  ui.setCap('dry',false);
  same(ui.advertised(),{min:16,max:30.5},'Fan alone: the firmware falls back to the compatibility range');
}

// Whole-policy rollback preserves the exact profile/band used by real export.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const low={setpointRanges:{auto:{selection:'manual',manualMin:10,manualMax:18}},heatThresh:12,coolThresh:16,autoUnit:false};
  const retained=mergeState(low,{trunc:true,power:true});
  const lowBackup=ui.exportFile(retained).settings;
  same([retained.autoUnit,lowBackup.rangeAutoMin,lowBackup.rangeAutoMax,lowBackup.heatThresh,lowBackup.coolThresh],
    [false,10,18,12,16],'omitted atomic policy retains profile, both band endpoints and ownership for export');

  const high={setpointRanges:{auto:{selection:'manual',manualMin:22,manualMax:30}},heatThresh:24,coolThresh:28,autoUnit:true};
  const replaced=mergeState(retained,{trunc:true,...high});
  const highBackup=ui.exportFile(replaced).settings;
  same([replaced.autoUnit,highBackup.rangeAutoMin,highBackup.rangeAutoMax,highBackup.heatThresh,highBackup.coolThresh],
    [true,22,30,24,28],'complete newer policy replaces all export inputs together');
  same([low.heatThresh,low.coolThresh,low.autoUnit],[12,16,false],'merging does not mutate the prior complete policy');
}

// Operational thresholds may be projected; backup keeps deliberate saved intent.
{
  const {newRanges}=require('./extract.js');
  const ui=newRanges();
  const live={heatThresh:24,coolThresh:26,savedHeatThresh:20,savedCoolThresh:25};
  const backup=ui.exportFile(live).settings;
  same([backup.heatThresh,backup.coolThresh],[20,25],'backup exports saved thresholds rather than discovery projection');
}

// ── Partial state frames ───────────────────────────────────────────────────
// pushState() rolls back whole sections when a frame outgrows its buffer and
// flags the loss with "trunc". The fields those sections carried are then
// MISSING, not zero, and toggleRoomMember() XORs against one of them.
{
  const prev = { roomMembers: 5, bleSensors: [{ i: 0, name: 'Kitchen' }], remoteModel: 'dial' };
  const full = { power: true, roomMembers: 5 };
  assert.strictEqual(mergeState(prev, full), full,
    'a complete frame replaces wholesale — no field goes sticky');
  assert.strictEqual(mergeState(prev, { power: true }).remoteModel, undefined,
    'a complete frame that stops sending remoteModel clears it');
  checks += 2;

  const merged = mergeState(prev, { trunc: true, power: true });
  assert.strictEqual(merged.roomMembers, 5, 'a truncated frame keeps the last roomMembers');
  assert.deepStrictEqual(merged.bleSensors, prev.bleSensors, 'a truncated frame keeps the last sensor list');
  assert.strictEqual(merged.power, true, 'the truncated frame still supplies what it did carry');
  assert.strictEqual(prev.roomMembers, 5, 'merging does not mutate the previous frame');
  checks += 4;

  // Present-and-zero is a real value and must win — the case `|0` could not
  // tell apart from absent.
  assert.strictEqual(mergeState(prev, { trunc: true, roomMembers: 0 }).roomMembers, 0,
    'a truncated frame that does carry roomMembers:0 clears the members');
  // Nothing to merge with: the very first frame after a reconnect.
  const first = { trunc: true, power: true };
  assert.strictEqual(mergeState(null, first), first, 'the first frame is passed through');
  checks += 2;
}

// The writes themselves, for the frame the merge cannot repair.
{
  const r = newRoom({ roomMembers: 0b1101 });
  r.toggleRoomMember(2);
  assert.deepStrictEqual(r.sent, [{ cmd: 'config', roomMembers: 0b1001 }],
    'toggling a member flips one bit and leaves the rest');
  assert.strictEqual(r.state().roomMembers, 0b1001, 'the optimistic repaint carries the same value');
  checks += 2;

  const r2 = newRoom({ roomMembers: 0b1001 });
  r2.toggleRoomMember(1);
  assert.deepStrictEqual(r2.sent, [{ cmd: 'config', roomMembers: 0b1011 }], 'toggling a member on');
  checks++;

  // roomMembers absent: refuse rather than compute from 0 and clear the rest.
  const partial = newRoom({ trunc: true, power: true });
  partial.toggleRoomMember(2);
  assert.deepStrictEqual(partial.sent, [], 'a member toggle on a frame without roomMembers writes nothing');
  checks++;

  const none = newRoom(null);
  none.toggleRoomMember(2);
  assert.deepStrictEqual(none.sent, [], 'a member toggle before any frame writes nothing');
  checks++;

  // The other two writes send the value they were handed, so a missing field
  // costs at most a redundant write — never a wrong one.
  const m = newRoom({ trunc: true });
  m.setRoomMode(1);
  m.selectRoomSingle(3);
  assert.deepStrictEqual(m.sent, [{ cmd: 'config', roomMode: 1 }, { cmd: 'config', roomSingle: 3 }],
    'mode/source writes still send the tapped value on a partial frame');
  checks++;

  const noop = newRoom({ roomMode: 1, roomSingle: 3 });
  noop.setRoomMode(1);
  noop.selectRoomSingle(3);
  assert.deepStrictEqual(noop.sent, [], 'mode/source writes skip a no-op tap');
  checks++;
}

// ── Serin Link selected but silent ─────────────────────────────────────────
// A dial that stops sending sensor frames drops hasLinkSensor, so the selected
// source used to vanish from the list, the hero fell back to the internal
// row's NAME ("Heat Pump Sensor · no reading"), no banner fired (the single-
// mode branch was BLE-only and stale-only), and the header pill sat in neutral
// gray. The card must keep the row visible with the cause, mark the built-in
// row as the sensor actually in use, and raise the state to caution tier.
{
  // The screenshot scenario: Link selected, dial offline 12 min, two healthy
  // BLE sensors (one with a low battery, which must NOT win the banner slot).
  const IDLE_LINK = {
    roomMode: 0, roomSingle: 1, roomStatus: 2, room: 20,
    hasLinkSensor: false, linkTemp: null, linkHumidity: null,
    linkActive: false, linkStale: false, linkStaleMs: 0,
    remoteBonded: true, remoteLive: false, remoteLastSeen: 720,
    bleEnabled: true,
    bleSensors: [
      { i: 0, name: 'Nightstand', type: 'Govee', temp: 24.3, age: 240000, active: true, stale: false, batt: 17, rssi: -80 },
      { i: 1, name: 'Wall', type: 'Govee', temp: 23.8, age: 180000, active: true, stale: false, batt: 100, rssi: -75 }
    ]
  };
  const { newRoomRender } = require('./extract.js');
  const ui = newRoomRender();

  // The selected source stays in the list, with the cause on the sub-line.
  const model = ui.roomSensors(IDLE_LINK);
  const link = model.find(m => m.bit === 1);
  assert.ok(link, 'Serin Link row renders while selected, even with no sensor frame yet');
  assert.strictEqual(link.sub, 'Dial offline · last seen 12m ago',
    'silent-dial row says why: offline, with last-seen age');
  assert.ok(!link.active && !link.stale, 'a never-reported link is neither active nor stale');
  checks += 3;

  const liveLink = ui.roomSensors(Object.assign({}, IDLE_LINK, { remoteLive: true }))
    .find(m => m.bit === 1);
  assert.strictEqual(liveLink.sub, 'Connected · no reading yet',
    'a live dial with no reading says so instead of claiming offline');
  const noDial = ui.roomSensors(Object.assign({}, IDLE_LINK, { remoteBonded: false, remoteLive: false }))
    .find(m => m.bit === 1);
  assert.strictEqual(noDial.sub, 'No dial paired', 'selected with no bonded dial names the real gap');
  checks += 2;

  // Unselected and never reported stays hidden (a sensor-less dial is not a row).
  assert.ok(!ui.roomSensors(Object.assign({}, IDLE_LINK, { roomSingle: 2 })).find(m => m.bit === 1),
    'an unselected, never-reported link stays out of the list');
  // …but an Average-mode membership keeps it visible the same way.
  assert.ok(ui.roomSensors(Object.assign({}, IDLE_LINK, { roomMode: 1, roomMembers: 0b0010 })).find(m => m.bit === 1),
    'an average-mode member renders even before its first frame');
  checks += 2;

  // Hero foot names the silent source, not the fallback sensor.
  ui.renderRoomHero(IDLE_LINK, model);
  assert.strictEqual(ui.els.heroFoot.textContent,
    'Built-in sensor · Serin Link is not reporting',
    'hero line names the sensor in use and the source that is silent');
  assert.strictEqual(ui.els.heroFoot.className, 'hero-foot warn', 'a fallback hero line is warn-tier');
  checks += 2;

  // The banner slot goes to the source failure, not the battery warning.
  ui.renderRoomBanner(IDLE_LINK, model);
  assert.strictEqual(ui.els.bleBanner.className, 'ble-banner caution',
    'selected-but-silent raises a caution banner');
  assert.ok(/Serin Link/.test(ui.els.bleBanner.textContent) &&
            /dial is offline/i.test(ui.els.bleBanner.textContent) &&
            /last seen 12m ago/.test(ui.els.bleBanner.textContent) &&
            /built-in/.test(ui.els.bleBanner.textContent),
    'banner states the source, the cause, and the fallback: ' + ui.els.bleBanner.textContent);
  checks += 2;

  // Header pill leaves neutral gray for caution orange.
  ui.renderRoomSummary(IDLE_LINK, model);
  assert.strictEqual(ui.els.roomDot.className, 'status-dot warning', 'summary dot is warning-tier');
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Serin Link · Not reporting',
    'summary pill says the source is not reporting');
  checks += 2;

  // The list shows reality: built-in row carries the highlight and "In use",
  // the configured-but-silent row sits idle with a muted "Selected" badge.
  const ih = ui.roomRowView(IDLE_LINK, model.find(m => m.bit === 0));
  assert.strictEqual(ih.cls, 'src-row sel', 'built-in row takes the selection highlight during fallback');
  assert.ok(ih.html.indexOf('status-dot') < 0, 'the built-in row carries no health dot');
  assert.ok(ih.html.indexOf('In use') >= 0, 'built-in row is labeled In use during fallback');
  assert.ok(ih.html.indexOf('src-lead radio"') >= 0, 'built-in row radio stays off: it is not the configured choice');
  const lh = ui.roomRowView(IDLE_LINK, link);
  assert.ok(lh.html.indexOf('status-dot idle') >= 0, 'silent link row keeps an idle dot');
  assert.ok(lh.html.indexOf('src-lead radio on') >= 0, 'silent link row keeps its radio: the configuration');
  assert.strictEqual(lh.cls, 'src-row', 'silent link row gives up the selection highlight');
  assert.ok(lh.html.indexOf('aria-checked="true"') >= 0, 'tap semantics still follow the configured selection');
  assert.ok(lh.html.indexOf('src-chev') >= 0 && ih.html.indexOf('src-chev') < 0,
    'sensors with an offset get an editor chevron; the built-in sensor has none');
  checks += 9;

  // A low battery is the sensor's own line, never the card banner.
  const lowRow = ui.roomRowView(IDLE_LINK, model.find(m => m.bit === 2));
  assert.ok(lowRow.html.indexOf('<span class="src-low">Battery 17%</span>') >= 0, 'low battery is marked on its row');
  assert.ok(ui.roomRowView(IDLE_LINK, model.find(m => m.bit === 3)).html.indexOf('100% battery') >= 0 ,
    'a healthy battery is plain text');
  assert.ok(lowRow.html.indexOf('Govee') < 0 && lowRow.html.indexOf('dBm') < 0,
    'type and signal stay out of the row');
  const healthy = Object.assign({}, IDLE_LINK, { roomSingle: 0, roomStatus: 0 });
  ui.renderRoomBanner(healthy, ui.roomSensors(healthy));
  assert.strictEqual(ui.els.bleBanner.style.display, 'none', 'a low battery alone raises no banner');
  checks += 4;

  // Stale Link now gets the single-mode warn banner (it was BLE-only).
  const staleSt = Object.assign({}, IDLE_LINK, {
    roomStatus: 1, hasLinkSensor: true, linkTemp: 24.2,
    linkActive: false, linkStale: true, linkStaleMs: 900000
  });
  const staleModel = ui.roomSensors(staleSt);
  ui.renderRoomBanner(staleSt, staleModel);
  assert.strictEqual(ui.els.bleBanner.className, 'ble-banner warn', 'stale link raises the warn banner');
  assert.ok(/Serin Link/.test(ui.els.bleBanner.textContent), 'stale banner names the link source');
  checks += 2;

  // Healthy selection regression: a live selected BLE row keeps Active + sel,
  // and the built-in row carries no fallback markers.
  const okSt = Object.assign({}, IDLE_LINK, { roomSingle: 2, roomStatus: 0 });
  const okModel = ui.roomSensors(okSt);
  const okRow = ui.roomRowView(okSt, okModel.find(m => m.bit === 2));
  assert.ok(okRow.cls === 'src-row sel' && okRow.html.indexOf('src-lead radio on') >= 0,
    'a healthy selected row keeps the highlight and its radio');
  const okInternal = ui.roomRowView(okSt, okModel.find(m => m.bit === 0));
  assert.ok(okInternal.html.indexOf('In use') < 0 && okInternal.cls === 'src-row',
    'the built-in row carries no fallback markers while a remote is live');
  checks += 2;
}

// ── Heat pump link down ────────────────────────────────────────────────────
// Every remote feed and every room-temperature poll rides the CN105 link. With
// it down, s.room is the LAST poll and nothing reaches the pump, yet the card
// printed that stale number under "Heat pump sees", badged the selection
// Active, and the Climate panel named the sensor in green. A bench unit not yet
// wired to the indoor unit read as "my sensor is ignored". Sensor readings,
// their ages and their own liveness dots are still true and must stay.
{
  const { newRoomRender } = require('./extract.js');
  const ui = newRoomRender();
  const SENSORS = [
    { i: 0, name: 'Living Room', type: 'Govee', temp: 22.4, age: 12000, active: true, stale: false, batt: 80, rssi: -70 },
    { i: 1, name: 'Bedroom', type: 'Govee', temp: 21.9, age: 40000, active: true, stale: false, batt: 90, rssi: -72 }
  ];
  const LIVE = {
    connected: true, room: 22.5, roomMode: 0, roomSingle: 2, roomStatus: 0,
    bleEnabled: true, bleSensors: SENSORS, hasLinkSensor: false
  };
  const OFF = Object.assign({}, LIVE, { connected: false, room: 20.5 });

  // The pump's reading is withheld only on an explicit false: a frame that
  // predates the field must keep rendering as before.
  assert.strictEqual(ui.pumpRoom(OFF), null, 'no pump reading while the link is down');
  assert.strictEqual(ui.pumpRoom(LIVE), 22.5, 'pump reading passes through while connected');
  assert.strictEqual(ui.pumpRoom({ room: 20 }), 20, 'a frame without connected is not offline');
  checks += 3;

  // Hero: no number, one neutral line naming what will be sent.
  let model = ui.roomSensors(OFF);
  ui.renderRoomHero(OFF, model);
  assert.strictEqual(ui.els.heroVal.textContent, '--', 'hero blanks while offline');
  assert.strictEqual(ui.els.heroFoot.textContent,
    'Not connected to the heat pump · Living Room will be sent when it reconnects',
    'hero foot explains the link, not the sensor');
  assert.strictEqual(ui.els.heroFoot.className, 'hero-foot', 'offline foot is neutral, not warn');
  checks += 3;

  ui.renderRoomHero(LIVE, ui.roomSensors(LIVE));
  assert.strictEqual(ui.els.heroVal.textContent, '22.5', 'connected hero still shows the echoed value');
  assert.strictEqual(ui.els.heroFoot.textContent, 'Living Room · 12s ago', 'connected hero line names the sensor and its age');
  checks += 2;

  // Rows: the selection stays highlighted but is not "Active"; sensor dots
  // keep meaning "this sensor is reporting", so a live selected sensor does
  // not go grey next to a live unselected one.
  const selRow = ui.roomRowView(OFF, model.find(m => m.bit === 2));
  assert.strictEqual(selRow.cls, 'src-row sel', 'selection highlight survives the outage');
  assert.ok(selRow.html.indexOf('src-lead radio on') >= 0 && selRow.html.indexOf('src-badge') < 0,
    'the selection is the radio; no badge claims the pump is using it');
  assert.ok(selRow.html.indexOf('status-dot active') >= 0, 'a live selected sensor keeps its live dot');
  assert.ok(ui.roomRowView(OFF, model.find(m => m.bit === 3)).html.indexOf('status-dot active') >= 0,
    'an unselected live sensor keeps its live dot too');
  const intRow = model.find(m => m.bit === 0);
  assert.strictEqual(intRow.temp, null, 'built-in row shows no reading while offline');
  checks += 5;

  // Fallback is a claim about what the pump reads; offline it cannot be made.
  const staleOff = Object.assign({}, OFF, { roomStatus: 1 });
  const staleModel = ui.roomSensors(staleOff);
  const fbInt = ui.roomRowView(staleOff, staleModel.find(m => m.bit === 0));
  assert.ok(fbInt.html.indexOf('In use') < 0 && fbInt.cls === 'src-row',
    'built-in row is not "In use" while offline');
  const fbSel = ui.roomRowView(staleOff, staleModel.find(m => m.bit === 2));
  assert.ok(fbSel.cls === 'src-row sel' && fbSel.html.indexOf('src-lead radio on') >= 0,
    'a stale selection keeps its highlight and radio while offline');
  // Not overridden by a live feed here, so only the link rule blanks it.
  assert.strictEqual(staleModel.find(m => m.bit === 0).temp, null,
    'built-in row shows no reading during an offline fallback');
  assert.ok(fbInt.html.indexOf('src-temp') < 0, 'built-in row renders no temperature during an offline fallback');
  checks += 4;

  // Banner: the sensor trouble stays, the claim about the pump goes.
  ui.renderRoomBanner(Object.assign({}, staleOff, { bleReverted: true }), staleModel);
  assert.ok(/No update from Living Room/.test(ui.els.bleBanner.textContent) &&
            !/built-in/.test(ui.els.bleBanner.textContent),
    'offline stale banner drops "reverted to the built-in sensor": ' + ui.els.bleBanner.textContent);
  ui.renderRoomBanner(staleOff, staleModel);
  assert.ok(/No update from/.test(ui.els.bleBanner.textContent), 'connected-style stale banner still fires offline');
  checks += 2;

  const silentOff = Object.assign({}, OFF, {
    roomSingle: 1, roomStatus: 2, remoteBonded: true, remoteLive: true
  });
  const silentModel = ui.roomSensors(silentOff);
  ui.renderRoomBanner(silentOff, silentModel);
  assert.strictEqual(ui.els.bleBanner.textContent, 'Serin Link is connected but has not sent a reading yet.',
    'offline no-reading banner drops "Using the heat pump\'s built-in sensor"');
  ui.renderRoomHero(silentOff, silentModel);
  assert.strictEqual(ui.els.heroFoot.textContent, 'Not connected to the heat pump',
    'a selection with no reading promises nothing on reconnect');
  checks += 2;

  // Built-in selected: nothing is sent, so the foot and labels say only that.
  const intOff = Object.assign({}, OFF, { roomSingle: 0 });
  const intModel = ui.roomSensors(intOff);
  const intSel = ui.roomRowView(intOff, intModel.find(m => m.bit === 0));
  assert.ok(intSel.html.indexOf('src-lead radio on') >= 0 && intSel.html.indexOf('src-badge') < 0,
    'selected built-in row keeps its radio and claims nothing while offline');
  assert.strictEqual(intModel.find(m => m.bit === 0).temp, null,
    'selected built-in row shows no reading while offline');
  assert.ok(intSel.html.indexOf('src-temp') < 0, 'selected built-in row renders no temperature while offline');
  checks += 2;
  ui.renderRoomHero(intOff, intModel);
  assert.strictEqual(ui.els.heroFoot.textContent, 'Not connected to the heat pump',
    'built-in selection: no "will be sent" promise');
  ui.renderRoomSummary(intOff, intModel);
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Heat pump offline',
    'built-in selection header does not repeat "heat pump"');
  checks += 3;

  // Section header: neutral, names the selection and the link.
  ui.renderRoomSummary(OFF, model);
  assert.strictEqual(ui.els.roomDot.className, 'status-dot idle', 'header dot idle while offline');
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Living Room · Heat pump offline',
    'header names the selection and the outage');
  assert.strictEqual(ui.els.roomStatusLabel.style.color, 'var(--text3)', 'header label is neutral grey');
  checks += 3;

  // Average: no number; the rows keep the sensor values; foot and header
  // follow the same rule. The built-in sensor is a note, not a row.
  const avgOff = Object.assign({}, OFF, {
    roomMode: 1, roomMembers: 0b1100, contrib: 0b1100, avgFeeding: true, effTemp: 22.15
  });
  const avgModel = ui.roomSensors(avgOff);
  ui.renderRoomHero(avgOff, avgModel);
  assert.strictEqual(ui.els.heroVal.textContent, '--', 'average hero blanks while offline');
  assert.ok(ui.roomRowView(avgOff, avgModel.find(m => m.bit === 2)).html.indexOf('src-lead check on') >= 0,
    'average rows are checkboxes');
  assert.strictEqual(ui.builtinNote(avgOff), 'Built-in sensor · backup when no sensor reports',
    'the built-in sensor is a backup note in Average');
  checks++;
  assert.strictEqual(ui.els.heroFoot.textContent,
    'Not connected to the heat pump · the average will be sent when it reconnects',
    'average foot explains the link');
  ui.renderRoomSummary(avgOff, avgModel);
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Average · Heat pump offline',
    'average header names the outage');
  checks += 4;

  // Average with nothing reporting: no fallback chip or banner clause naming
  // the pump's sensor, and the built-in row shows no reading.
  const fbAvgOff = Object.assign({}, avgOff, {
    contrib: 0, avgFeeding: false, avgFallback: true, exclStale: 0b1100
  });
  const fbAvgModel = ui.roomSensors(fbAvgOff);
  assert.strictEqual(fbAvgModel.find(m => m.bit === 0).temp, null,
    'average built-in row shows no reading while offline');
  ui.renderRoomHero(fbAvgOff, fbAvgModel);
  assert.ok(!/in use/.test(ui.builtinNote(fbAvgOff)), 'the note does not claim the built-in sensor is in use while offline');
  assert.strictEqual(ui.els.heroFoot.textContent, 'Not connected to the heat pump',
    'average with no live member promises nothing on reconnect');
  ui.renderRoomBanner(fbAvgOff, fbAvgModel);
  assert.strictEqual(ui.els.bleBanner.textContent, 'No sensor is reporting.',
    'average fallback banner drops the built-in clause while offline');
  ui.renderRoomSummary(fbAvgOff, fbAvgModel);
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Heat pump offline',
    'average fallback header names only the outage');
  checks += 5;

  // Connected fallback keeps its existing copy.
  const fbAvgOn = Object.assign({}, fbAvgOff, { connected: true });
  ui.renderRoomBanner(fbAvgOn, ui.roomSensors(fbAvgOn));
  assert.ok(/uses its built-in sensor until one returns/.test(ui.els.bleBanner.textContent),
    'connected average fallback banner names what covers');
  ui.renderRoomHero(fbAvgOn, ui.roomSensors(fbAvgOn));
  assert.strictEqual(ui.els.heroFoot.textContent, 'Built-in sensor · no sensor is reporting',
    'connected average fallback hero names the sensor in use');
  assert.strictEqual(ui.builtinNote(fbAvgOn), 'Built-in sensor · in use until a sensor reports',
    'connected average fallback note says the built-in sensor is in use');
  ui.renderRoomSummary(fbAvgOn, ui.roomSensors(fbAvgOn));
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Average · none reporting',
    'the header keeps the mode during a fallback');
  checks += 4;

  // Healthy average: the hero names its contributors once; a one-sensor
  // average still reads as an average in the header.
  const avgOn = Object.assign({}, avgOff, { connected: true, effAge: 12000 });
  ui.renderRoomHero(avgOn, ui.roomSensors(avgOn));
  assert.strictEqual(ui.els.heroFoot.textContent, 'Average of Living Room and Bedroom · 12s ago');
  const oneOn = Object.assign({}, avgOn, { roomMembers: 0b0100, contrib: 0b0100 });
  ui.renderRoomHero(oneOn, ui.roomSensors(oneOn));
  assert.strictEqual(ui.els.heroFoot.textContent, 'Living Room only · 12s ago');
  ui.renderRoomSummary(oneOn, ui.roomSensors(oneOn));
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Average · 1 sensor');
  const offsetOn = Object.assign({}, oneOn, { roomOffs: [0, 0, -10, 0] });
  const offRow = ui.roomRowView(offsetOn, ui.roomSensors(offsetOn).find(m => m.bit === 2)).html;
  assert.ok(/class="src-temp">21\.4°<span class="adj">offset −1\.8°<\/span>/.test(offRow),
    'a row shows the offset-applied value and names the offset in the display unit: ' + offRow);
  checks += 4;

  // Bluetooth off: the configured sensors stay listed, dimmed and untappable,
  // and the toggle row names what dropped out.
  const btOff = Object.assign({}, LIVE, { bleEnabled: false, roomStatus: 2 });
  const btModel = ui.roomSensors(btOff);
  const btRow = ui.roomRowView(btOff, btModel.find(m => m.bit === 2));
  assert.ok(btRow.cls === 'src-row dim' && / disabled>/.test(btRow.html) && btRow.html.indexOf('Bluetooth off') >= 0 &&
            btRow.html.indexOf('src-lead radio on') >= 0,
    'a Bluetooth-off selection is dimmed, untappable, and still shown as the choice');
  assert.strictEqual(ui.bleOffCaution(btOff, btModel), 'Living Room is not used while Bluetooth sensors are off.');
  assert.strictEqual(ui.bleOffCaution(LIVE, ui.roomSensors(LIVE)), '', 'no caution while Bluetooth is on');
  assert.strictEqual(ui.bleOffCaution(Object.assign({}, btOff, { roomSingle: 0 }), btModel), '',
    'no caution when no Bluetooth sensor is in use');
  checks += 4;

  // The firmware reports that state as "no reading" (bench, 2026-11-10). The
  // cause is the user's switch, so the card says that once, on the toggle
  // row, and does not call the sensor silent in the hero, banner or header.
  ui.renderRoomHero(btOff, btModel);
  assert.strictEqual(ui.els.heroFoot.textContent, 'Built-in sensor · Bluetooth sensors are off');
  assert.strictEqual(ui.els.heroFoot.className, 'hero-foot', 'Bluetooth off is not a warning');
  ui.renderRoomBanner(btOff, btModel);
  assert.strictEqual(ui.els.bleBanner.style.display, 'none', 'no "no reading" banner for a switched-off sensor');
  ui.renderRoomSummary(btOff, btModel);
  assert.strictEqual(ui.els.roomStatusLabel.textContent, 'Living Room · Bluetooth off');
  assert.strictEqual(ui.els.roomDot.className, 'status-dot idle', 'header is neutral while Bluetooth is off');
  // A silent Serin Link is still a fault while Bluetooth is off.
  const linkOff = Object.assign({}, btOff, { roomSingle: 1, remoteBonded: true, remoteLive: true });
  ui.renderRoomBanner(linkOff, ui.roomSensors(linkOff));
  assert.ok(/Serin Link/.test(ui.els.bleBanner.textContent) && ui.els.bleBanner.style.display !== 'none',
    'Bluetooth off does not hide a Serin Link fault');
  checks += 6;

  // Offset buttons step the stored tenths of a degree C, so they are exact
  // and reversible whatever unit the page shows.
  let o = 0;
  o = ui.nextOffsetTenths(o, -1); o = ui.nextOffsetTenths(o, -1);
  assert.strictEqual(o, -10, 'two presses down is 1.0 °C');
  o = ui.nextOffsetTenths(o, 1); o = ui.nextOffsetTenths(o, 1);
  assert.strictEqual(o, 0, 'two presses up returns to exactly zero');
  assert.strictEqual(ui.nextOffsetTenths(97, 1), 99, 'clamped at +9.9 °C');
  assert.strictEqual(ui.nextOffsetTenths(-99, -1), -99, 'clamped at −9.9 °C');
  assert.strictEqual(ui.nextOffsetTenths(undefined, 1), 5, 'an absent offset steps from zero');
  checks += 5;

  // Climate panel source line under the Room reading.
  assert.deepStrictEqual(ui.tempSourceView(LIVE), { label: 'Living Room', live: true, stale: false },
    'connected source line is unchanged');
  assert.deepStrictEqual(ui.tempSourceView(OFF),
    { label: 'Living Room · heat pump offline', live: false, stale: false },
    'offline source line drops the green and names the outage');
  assert.deepStrictEqual(ui.tempSourceView(intOff),
    { label: 'Heat pump offline', live: false, stale: false },
    'built-in selection source line does not repeat "heat pump"');
  assert.deepStrictEqual(ui.tempSourceView(avgOff),
    { label: 'Average · 2 sensors · heat pump offline', live: false, stale: false },
    'average source line names the outage');
  checks += 4;
}

// The Climate panel lines live in onState(), outside the extracted block, so
// pin that they go through the helpers above.
{
  const fs = require('fs');
  const path = require('path');
  const src = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
  assert.ok(/roomTemp\.textContent\s*=\s*fmtReadingTemp\(\s*pumpRoom\(\s*s\s*\)\s*\)/.test(src),
    'Climate Room reading must go through pumpRoom()');
  assert.ok(/\$\('roomDeg'\)\.hidden\s*=\s*\(\s*pumpRoom\(\s*s\s*\)\s*==\s*null\s*\)/.test(src),
    'Climate degree sign must hide with the pumpRoom() reading');
  assert.ok(/tempSourceView\(\s*s\s*\)/.test(src.slice(src.indexOf('function onState('))),
    'Climate source line must go through tempSourceView()');
  assert.ok(/pumpOffline\(\s*s\s*\)\s*\?\s*'\.'\s*:\s*" — using the heat pump's internal sensor\."/.test(src),
    'Link card stale banner must drop the internal-sensor clause while offline');
  checks += 4;
}

// The merge above is only reachable because onState() actually calls it, and
// that line lives outside the extracted block — deleting it would leave every
// test here green while restoring the bug. Pin it on the source text, the same
// way test/web_syntax asserts on the shipped HTML.
{
  const fs = require('fs');
  const path = require('path');
  const src = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
  const onState = src.slice(src.indexOf('function onState('));
  const body = onState.slice(0, onState.indexOf('lastState=s'));
  assert.ok(/s\s*=\s*mergeState\s*\(\s*lastState\s*,\s*s\s*\)/.test(body),
    'onState() must merge the incoming frame before assigning lastState');
  checks++;
}

// The firmware refuses restart / hkReset / wifiForget frames without their
// typed confirm word (main/web_ws.cpp). The page must send exactly those words,
// and must not render a missing setup code (sent only while unpaired) as text.
{
  const fs = require('fs');
  const path = require('path');
  const src = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
  [['restart', 'RESTART'], ['hkReset', 'RESET'], ['wifiForget', 'FORGET'], ['factoryReset', 'ERASE']]
    .forEach(function (p) {
      assert.ok(src.includes("send({cmd:'" + p[0] + "',confirm:'" + p[1] + "'})"),
        p[0] + ' must send confirm ' + p[1]);
      checks++;
    });
  assert.ok(src.includes("hkSetupCodeEl.textContent=s.hkSetupCode||'--'"),
    'absent setup code must render as a placeholder');
  checks++;
}

// Forget-all removes every bond and restarts, so an accidental confirmation
// must not send it. Exercise the shipped typed prompt and click handlers;
// single-dial forget still uses the plain browser confirmation.
{
  const fs = require('fs');
  const path = require('path');
  const vm = require('vm');
  const src = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
  const typed = src.slice(src.indexOf('  function typedConfirm('), src.indexOf('  window.factoryReset='));
  const handlers = src.slice(src.indexOf("  document.getElementById('forgetRemoteBtn').addEventListener"),
    src.indexOf("  document.getElementById('pairRemoteBtn').addEventListener"));
  const dialCmd = src.match(/function forgetDialCmd\(mac\)\{[^\n]*\}/)[0];
  const create = vm.runInThisContext('(function(answer,count){\n' +
    'var sent=[],prompts=[],confirms=[],callbacks={},remoteDialCount=count;\n' +
    'function prompt(msg){prompts.push(msg);return answer}\n' +
    'function confirm(msg){confirms.push(msg);return true}\n' +
    'function showToast(){}\n' +
    'function send(msg){sent.push(msg)}\n' +
    'var document={getElementById:function(id){return {addEventListener:function(type,cb){callbacks[id]=cb}}}};\n' +
    typed + dialCmd + '\n' + handlers + '\n' +
    'return {sent:sent,prompts:prompts,confirms:confirms,callbacks:callbacks};})',
    { filename: 'web/index.html#forget-commands' });

  for (const count of [0, 3]) {
    for (const answer of [null, '', 'RESET', 'FORGETTING']) {
      const ui = create(answer, count);
      ui.callbacks.forgetRemoteBtn();
      same(ui.sent, [], 'forget-all sends nothing for cancelled or incorrect typed input');
      assert.strictEqual(ui.prompts.length, 1, 'forget-all asks for a typed word');
      assert.ok(ui.prompts[0].includes('Type FORGET to confirm:'), 'forget-all prompt asks for FORGET');
      assert.ok(/restart/.test(ui.prompts[0]), 'forget-all prompt explains the restart');
      same(ui.confirms, [], 'forget-all uses the typed prompt');
      checks += 3;
    }
    for (const answer of ['FORGET', ' forget ']) {
      const ui = create(answer, count);
      ui.callbacks.forgetRemoteBtn();
      same(ui.sent, [{ cmd: 'forgetRemote', confirm: 'FORGET' }],
        'forget-all sends the exact confirm word after typed confirmation');
    }
  }

  const one = create(null, 3);
  one.callbacks.remoteDialList({ target: { closest: function () {
    return { getAttribute: function () { return 'AA:BB:CC:DD:EE:FF'; } };
  } } });
  same(one.sent, [{ cmd: 'forgetDial', mac: 'AA:BB:CC:DD:EE:FF' }], 'single-dial forget sends only its MAC');
  same(one.prompts, [], 'single-dial forget needs no typed word');
  assert.strictEqual(one.confirms.length, 1, 'single-dial forget keeps plain browser confirm');
  checks++;

  // Pin the server guard before the destructive call, consistent with the
  // existing firmware source checks in this suite.
  const ws = fs.readFileSync(path.join(__dirname, '..', '..', 'main', 'web_ws.cpp'), 'utf8');
  const begin = ws.indexOf('} else if (strcmp(cmd, "forgetRemote") == 0) {');
  const branch = ws.slice(begin, ws.indexOf('} else if (strcmp(cmd, "forgetDial")', begin));
  assert.ok(/if\s*\(!webConfirmed\(msg, "FORGET"\)\)\s*\{[\s\S]*?sendWsText\([\s\S]*?return;\s*\}/.test(branch),
    'forgetRemote must reject frames without exact FORGET confirmation');
  assert.ok(branch.indexOf('webConfirmed') < branch.indexOf('espnow_forget_and_restart()'),
    'forgetRemote must check confirmation before removing bonds and restarting');
  checks += 2;
}

// Once paired the firmware sends no setup code or URI, so the page must not
// offer a Show Setup Code control, must say why, and must clear a QR drawn
// before the pairing.
{
  const fs = require('fs');
  const path = require('path');
  const src = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
  assert.ok(src.includes("$('hkShowSetupBtn').style.display=hkPairedNow?'none':''"),
    'Show Setup Code button must be hidden while paired');
  assert.ok(src.includes('id="hkSetupHidden"') &&
    src.includes("$('hkSetupHidden').style.display=hkPairedNow?'':'none'") &&
    src.includes('Setup code hidden after pairing'),
    'paired state must explain the hidden setup code');
  assert.ok(/else if\(!s\.hkSetupURI&&lastQRURI\)\{\s*lastQRURI='';\s*qrCanvas\.getContext\('2d'\)\.clearRect/.test(src),
    'an empty setup URI must clear the drawn QR and lastQRURI');
  checks += 3;

  // Firmware side, pinned on source text: the set handler only acts on a
  // target that is a finite number, and the Origin check runs before the 101.
  const ws = fs.readFileSync(path.join(__dirname, '..', '..', 'main', 'web_ws.cpp'), 'utf8');
  assert.ok(/cJSON_IsNumber\(value\).*std::isfinite\(value->valuedouble\)/.test(ws),
    'set targets must be gated on JSON numeric type and finite values');
  const srv = fs.readFileSync(path.join(__dirname, '..', '..', 'main', 'web_server.cpp'), 'utf8');
  assert.ok(/\.ws_pre_handshake_cb\s*=\s*wsPreHandshake/.test(srv),
    '/ws must register the Origin check as ws_pre_handshake_cb');
  checks += 2;
}

// ── Add Sensor session ─────────────────────────────────────────────────────
// Sensors can take minutes to show up, so the scan stays open until the user
// picks one or stops it. While it runs, the button is Stop and a status line
// counts up from the firmware's elapsed time, which every browser shares.
{
  const { bleScanView } = require('./extract.js');
  const open = bleScanView(true, 75, false);
  assert.strictEqual(open.btn, 'Stop Scanning', 'an open session turns the button into Stop');
  assert.strictEqual(open.disabled, false, 'Stop must be clickable');
  assert.strictEqual(open.scanning, true);
  assert.ok(/^Searching\u2026 1:15\./.test(open.status), 'elapsed time reads m:ss: ' + open.status);
  assert.ok(/a minute or more/.test(open.status), 'status sets the expectation that sensors are slow');
  assert.ok(/ 0:05\./.test(bleScanView(true, 5, false).status), 'seconds are zero-padded');
  const idle = bleScanView(false, 0, false);
  assert.deepStrictEqual(idle, { btn: 'Add Sensor\u2026', disabled: false, scanning: false, status: '' },
    'no session: plain Add Sensor with no status line');
  const full = bleScanView(false, 0, true);
  assert.strictEqual(full.btn, 'Sensor list full');
  const off = bleScanView(true, 30, false, true);
  assert.ok(off.disabled && !off.scanning && /Turn on Bluetooth Sensors/.test(off.btn),
    'with Bluetooth off the control stays, disabled, and says why');
  checks++;
  assert.strictEqual(full.disabled, true, 'a full list cannot start a scan');
  // A session that is already open still shows Stop even if the list filled,
  // so it can always be ended.
  assert.strictEqual(bleScanView(true, 0, true).disabled, false);
  checks += 10;
}

// ── Auto set point ─────────────────────────────────────────────────────────
// Only the mode this boot runs picks the control, and a frame without the
// field (a rolled-back section) is the default Range.
{
  const {autoView,singleHeadline,restartPending}=require('./extract.js');
  const on={mode:'auto',power:true,connected:true};
  same(autoView(on),'range','a frame without the field is Range');
  same(autoView({...on,autoSingleBoot:false}),'range','Range boot shows the band');
  same(autoView({...on,autoSingleBoot:true}),'single','Single boot shows the slider');
  same(autoView({...on,autoSingle:true,autoSingleBoot:false}),'range','a saved switch waits for the restart');
  same(autoView({...on,mode:'heat'}),null,'not Auto: no Auto view');
  same(autoView({...on,power:false}),null,'off: no Auto view');
  same(autoView({...on,connected:false}),null,'link down: no Auto view');
  same(autoView(null),null,'no state yet: no Auto view');
  same(singleHeadline({power:true,mode:'auto'},null),'Set','Range Auto with the link down keeps its label');
  same(singleHeadline({power:true,mode:'auto'},'single'),'Auto at','Single names the setpoint, never an idle state');
  same(singleHeadline({power:true,mode:'heat'},null),'Heating to','Heat is unchanged');
  same(singleHeadline({power:false,mode:'auto'},'single'),'Off','off wins');
  same(restartPending({modeMask:31,modeMaskBoot:31}),false,'nothing pending');
  same(restartPending({modeMask:15,modeMaskBoot:31}),true,'a mask change still asks for a restart');
  same(restartPending({modeMask:31,modeMaskBoot:31,autoSingle:true,autoSingleBoot:false}),true,'a saved Single asks for a restart');
  same(restartPending({modeMask:31,modeMaskBoot:31,autoSingle:false,autoSingleBoot:true}),true,'a saved Range asks for a restart');
  same(restartPending({modeMask:31,modeMaskBoot:31,autoSingle:true,autoSingleBoot:true}),false,'Single in force asks for nothing');
}
{
  const {newRanges}=require('./extract.js');
  const unknown=newRanges();
  unknown.pickAutoSingle(true);
  same(unknown.addEdits({cmd:'config'}),{cmd:'config'},'no mode reported yet: nothing to edit or send');
  const ui=newRanges();
  ui.render({setpointRanges:{},autoSingle:true});
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'an unchanged mode stays off the wire');
  same(saveIdle(ui),[true,true],'a reported mode leaves Save resting');
  ui.pickAutoSingle(false);
  same(ui.addEdits({cmd:'config'}),{cmd:'config',autoSingle:false},'a changed mode is sent');
  same(saveIdle(ui),[false,false],'a changed mode lights Save');
  ui.render({setpointRanges:{},autoSingle:true});
  same(ui.addEdits({cmd:'config'}),{cmd:'config',autoSingle:false},'a state push keeps the unsaved pick');
  ui.pickAutoSingle(true);
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'picking the saved mode again leaves nothing to send');
  same(saveIdle(ui),[true,true],'and Save rests');
  ui.pickAutoSingle(false);
  ui.submit(ui.addEdits({cmd:'config'}),'Settings saved');
  ui.ack({requestId:1,ok:true});
  same(ui.addEdits({cmd:'config'}),{cmd:'config'},'an acknowledged save leaves nothing to send');
  ui.render({setpointRanges:{},autoSingle:false});
  same(saveIdle(ui),[true,true],'and the next push agrees');
  same(ui.exportFile({autoSingle:true}).settings.autoSingle,true,'backup carries the saved mode');
  assert.strictEqual('autoSingle' in ui.exportFile({setpointRanges:{}}).settings,false,'a state without the field exports no key');
  checks++;
  const page=newRanges();
  page.render({setpointRanges:{},autoSingle:true});
  page.applyCaps(31);
  page.openPage('auto');
  same(page.els.mpAuto.hidden,false,'the Auto page offers the setting');
  same([page.els.mpSpRange['aria-checked'],page.els.mpSpSingle['aria-checked']],['false','true'],'and shows the saved mode');
  page.openPage('heat');
  same(page.els.mpAuto.hidden,true,'no other mode page does');
  page.applyCaps(15);
  page.openPage('auto');
  same(page.els.mpAuto.hidden,true,'nor the Auto page while Auto is off');
}

(async function(){
  const {newRanges}=require('./extract.js');
  async function importFile(ui,settings){
    ui.import({files:[{text:()=>Promise.resolve(JSON.stringify({app:'cn105-homekit-settings',settings}))}],value:'file'});
    await new Promise(resolve=>setImmediate(resolve));
  }
  const malformed=newRanges();
  await importFile(malformed,{rangeHeatSource:'manual',rangeHeatMin:10,heatThresh:20,coolThresh:25});
  same(malformed.sent,[],'malformed import sends no partial profile or band');
  const invalidBand=newRanges();
  await importFile(invalidBand,{rangeHeatSource:'manual',rangeHeatMin:10,rangeHeatMax:31,heatThresh:'bad'});
  same(invalidBand.sent,[],'invalid imported band sends nothing');
  const equalBounds=newRanges();
  await importFile(equalBounds,{rangeHeatSource:'manual',rangeHeatMin:22,rangeHeatMax:22,heatThresh:20});
  same(equalBounds.sent,[],'empty imported range sends no profile or band');
  const good=newRanges();
  await importFile(good,{rangeAutoSource:'manual',rangeAutoMin:10,rangeAutoMax:31,heatThresh:12,coolThresh:16});
  same(good.sent,[{cmd:'config',rangeAutoSource:'manual',rangeAutoMin:10,rangeAutoMax:31,heatThresh:12,coolThresh:16,requestId:1}],'range and band import is one checked transaction');
  same(good.toasts,[],'import waits for its acknowledgment');
  good.ack({requestId:99,ok:true});
  same(good.toasts,[],'unrelated ack cannot approve import');
  good.ack({requestId:1,ok:true});
  same(good.toasts,['Settings imported'],'matching ack confirms persisted import');
  const old=newRanges();
  await importFile(old,{deviceName:'Old backup',heatThresh:20,coolThresh:25});
  same(old.sent,[{cmd:'config',deviceName:'Old backup',heatThresh:20,coolThresh:25,requestId:1}],'old backup leaves range choices untouched');
  const single=newRanges();
  await importFile(single,{autoSingle:true});
  same(single.sent,[{cmd:'config',autoSingle:true,requestId:1}],'a backup restores the Auto setpoint mode');
  const range=newRanges();
  await importFile(range,{autoSingle:false});
  same(range.sent,[{cmd:'config',autoSingle:false,requestId:1}],'including Range');
  const handEdited=newRanges();
  await importFile(handEdited,{autoSingle:'yes'});
  same(handEdited.sent,[{cmd:'config',requestId:1}],'only a boolean is forwarded');

  // Monotonic stateRev + FIFO per-key pending holds prevent 1 Hz push flapping.
  {
    const { newStateSync } = require('./extract.js');
    let now = 1000;
    const sync = newStateSync(() => now);
    same(sync.accept({ stateRev: 5 }), true, 'initial stateRev accepted');
    same(sync.accept({ stateRev: 5 }), true, 'steady-state equal stateRev accepted');
    same(sync.accept({ stateRev: 4 }), false, 'stale lower stateRev dropped');

    // Interleaved commands: cmd 1 (set -> rev 6) then cmd 2 (config on hkSvc -> rev 7).
    sync.noteWrite('set');
    sync.noteWrite('config');
    sync.hold('hkSvc');
    same(sync.held('hkSvc', { stateRev: 5 }), true, 'in-flight 1 Hz frame stays held');
    same(sync.held('hkSvc', { stateRev: 6 }), true, 'earlier command ack does not release later key');
    same(sync.held('hkSvc', { stateRev: 7 }), false, 'matching stateRev releases key');
    same(sync.held('hkSvc', { stateRev: 7 }), false, 'released key stays released');

    // Rapid repeated clicks on the same key stay held until the final ack.
    same(sync.accept({ stateRev: 7 }), true, 'advance rev to 7');
    sync.noteWrite('config'); sync.hold('room'); // needs 8
    sync.noteWrite('config'); sync.hold('room'); // needs 9
    sync.noteWrite('config'); sync.hold('room'); // needs 10
    same(sync.held('room', { stateRev: 8 }), true, 'first ack keeps room held');
    same(sync.held('room', { stateRev: 9 }), true, 'second ack keeps room held');
    same(sync.held('room', { stateRev: 10 }), false, 'final ack releases room');

    // Safety deadline releases even if an ack never arrives, and pendingSeq self-heals.
    same(sync.accept({ stateRev: 10 }), true, 'advance rev to 10');
    sync.noteWrite('config'); sync.hold('beta', 3000);
    now += 2999;
    same(sync.held('beta', { stateRev: 10 }), true, 'held before safety deadline');
    now += 2;
    same(sync.held('beta', { stateRev: 10 }), false, 'safety deadline self-heals stuck hold');
    // A subsequent write after an unacked write must NOT suffer permanent +1 skew.
    sync.noteWrite('config'); sync.hold('logLevel');
    same(sync.held('logLevel', { stateRev: 11 }), false, 'pendingSeq self-healed so next write releases on rev+1');

    // Reconnect resets revision tracking so a rebooted device (stateRev=1) is accepted.
    sync.reset();
    same(sync.accept({ stateRev: 1 }), true, 'post-reconnect lower stateRev accepted after reset');
    same(sync.accept({}), true, 'legacy frame without stateRev accepted');

    // Pin dual-slider drag guard and timer cancellation on the shipped HTML.
    const fs = require('fs');
    const path = require('path');
    const html = fs.readFileSync(path.join(__dirname, '..', '..', 'web', 'index.html'), 'utf8');
    assert.ok(html.includes('if(!dualLocked&&!dualDragging&&!keyHeld(\'dual\',s)'), 'renderDual must guard active drags and pending acks');
    assert.ok(html.includes('if(dualLockTimer) clearTimeout(dualLockTimer);'), 'armDualLock must cancel previous unlock timer');
    checks += 2;
  }

  console.log('PASS: web state handling ('+checks+' checks plus range transactions)');
})().catch(function(e){console.error(e);process.exitCode=1});
