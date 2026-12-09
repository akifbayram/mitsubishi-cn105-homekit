#define CASE(name) if (!strcmp(argv[1], name))
int main(int, char** argv) {
 Pump pump; CN105Controller c;
 CASE("poll_after_rollover") {
  now_ms=UINT32_MAX-1000;c.begin(&pump);ticks(c);
  CHECK(pump.infos==5);int before=pump.infos;
  now_ms=1000;ticks(c,640,100);
  CHECK(pump.infos>=before+100);CHECK(pump.connects==1);CHECK(c.isHealthy());
 }
 CASE("receive_time_does_not_restart_poll_early") {
  now_ms=5000;pump.readCostMs=1;c.begin(&pump);ticks(c);
  CHECK(pump.infos==5);ticks(c,20,10);CHECK(pump.infos==5);
 }
 CASE("set_deferral_across_rollover") {
  now_ms=UINT32_MAX-3000;c.begin(&pump);ticks(c);
  now_ms=UINT32_MAX-500;  // Poll due; SET wins, then requires a quiet period.
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();int before=pump.infos;
  now_ms+=CN105_DEFER_DELAY-1;c.loop();CHECK(pump.infos==before);
  ++now_ms;c.loop();CHECK(pump.infos==before+1);ticks(c);CHECK(pump.infos==before+5);
 }
 CASE("remote_deferral_across_rollover") {
  now_ms=UINT32_MAX-3000;c.begin(&pump);ticks(c);
  now_ms=UINT32_MAX-500;
  c.sendRemoteTemperature(19);c.loop();int before=pump.infos;
  now_ms+=CN105_DEFER_DELAY-1;c.loop();CHECK(pump.infos==before);
  ++now_ms;c.loop();CHECK(pump.infos==before+1);
 }
 CASE("reconnect_polls_immediately") {
  now_ms=UINT32_MAX-1000;c.begin(&pump);ticks(c);
  pump.responding=false;now_ms+=15000;ticks(c);CHECK(!c.isHealthy());
  pump.responding=true;now_ms+=4000;int before=pump.infos;ticks(c);
  CHECK(c.isHealthy());CHECK(pump.infos>=before+5);
 }
 CASE("remote_written_since_boot_latches_on_first_send") {
  // main.cpp persists "this device has fed the pump" off this flag; a bare
  // boot, polling included, must not trip it.
  now_ms=5000;c.begin(&pump);ticks(c,100,100);CHECK(!c.remoteWrittenSinceBoot());
  c.sendRemoteTemperature(21);CHECK(c.remoteWrittenSinceBoot());
  ticks(c,100,100);CHECK(c.remoteWrittenSinceBoot());
 }
 CASE("first_connect_no_clear_unless_enabled") {
  // Default: a device that was never told it fed the pump leaves the
  // register alone — it may belong to a wall controller, not to us.
  now_ms=5000;c.begin(&pump);ticks(c,100,100);
  CHECK(c.isHealthy());CHECK(pump.remoteClears==0);CHECK(pump.remoteSets==0);
 }
 CASE("first_connect_clears_when_enabled_and_no_source_feeds") {
  now_ms=5000;c.enableBootClear(true);c.begin(&pump);ticks(c);
  CHECK(pump.infos==5);            // the first poll still runs straight after the handshake
  CHECK(pump.remoteClears==1);CHECK(pump.remoteSets==0);
  ticks(c,100,100);CHECK(pump.remoteClears==1);
  // Drain the reply already queued before simulating a 15 s silent link.
  pump.responding=false;ticks(c);now_ms+=15000;ticks(c);CHECK(!c.isHealthy());
  pump.responding=true;now_ms+=4000;ticks(c,100,100);
  CHECK(c.isHealthy());CHECK(pump.remoteClears==1);   // first connect after boot only
 }
 CASE("first_connect_no_clear_when_source_feeds") {
  now_ms=5000;c.enableBootClear(true);c.sendRemoteTemperature(21);c.begin(&pump);ticks(c,100,100);
  CHECK(pump.remoteSets==1);CHECK(pump.remoteClears==0);
 }
 CASE("first_connect_no_clear_when_source_starts_during_first_poll") {
  now_ms=5000;c.enableBootClear(true);c.begin(&pump);c.loop();now_ms+=10;c.loop();CHECK(c.isConnected());
  c.sendRemoteTemperature(21);ticks(c,100,100);
  CHECK(pump.remoteSets==1);CHECK(pump.remoteClears==0);
 }
 CASE("enhanced_to_legacy_reconnect_changes_wire_encoding") {
  now_ms=5000;c.begin(&pump);ticks(c);CHECK(c.quantizeSetpoint(22.5f)==22.5f);
  pump.legacy=true;now_ms+=4000;c.begin(&pump);ticks(c);
  CHECK(c.quantizeSetpoint(22.5f)==22);
  c.setTargetTemp(23.5f);c.sendPendingChanges();ticks(c);
  CHECK(pump.legacyC==23);CHECK(pump.sent.back()[19]==0);
 }
 // External Auto changes: a wall controller or IR remote writing the Auto
 // setpoint, or putting the unit into Auto, is a SETTINGS change this
 // controller did not command. Pump SETTINGS: target 172 = 22.0, 166 = 19.0.
 CASE("external_setpoint_change_counted_after_baseline") {
  now_ms=5000;c.begin(&pump);ticks(c);CHECK(c.externalAutoChanges()==0);
  pump.target=166;ticks(c,300,10);CHECK(c.externalAutoChanges()==1);
  ticks(c,300,10);CHECK(c.externalAutoChanges()==1);
 }
 CASE("own_set_not_counted") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();ticks(c,300,10);
  CHECK(pump.target==176);CHECK(c.getState().targetTemp==24);CHECK(c.externalAutoChanges()==0);
 }
 CASE("own_set_answered_with_other_value_not_counted") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();CHECK(pump.sets==1);
  pump.target=170;   // the unit clamps our 24 to 21 while our SET is in flight
  ticks(c,300,10);CHECK(c.getState().targetTemp==21);CHECK(c.externalAutoChanges()==0);
 }
 CASE("change_before_our_send_goes_out_is_external") {
  now_ms=5000;c.begin(&pump);ticks(c);
  pump.target=166;now_ms+=CN105_UPDATE_INTERVAL;c.loop();   // SETTINGS requested, answer queued
  c.setTargetTemp(24);c.sendPendingChanges();ticks(c,300,10); // staged, not yet sent, when it lands
  CHECK(c.externalAutoChanges()==1);CHECK(pump.target==176);
 }
 CASE("external_auto_entry_counted") {
  pump.mode=CN105_MODE_HEAT;now_ms=5000;c.begin(&pump);ticks(c);CHECK(c.externalAutoChanges()==0);
  pump.mode=CN105_MODE_AUTO;ticks(c,300,10);CHECK(c.externalAutoChanges()==1);
 }
 CASE("own_auto_entry_not_counted") {
  pump.mode=CN105_MODE_HEAT;now_ms=5000;c.begin(&pump);ticks(c);
  c.setMode(CN105_MODE_AUTO);c.sendPendingChanges();ticks(c,300,10);
  CHECK(c.getState().mode==CN105_MODE_AUTO);CHECK(c.externalAutoChanges()==0);
 }
 CASE("external_power_on_in_auto_counted") {
  pump.power=false;now_ms=5000;c.begin(&pump);ticks(c);CHECK(c.externalAutoChanges()==0);
  pump.power=true;ticks(c,300,10);CHECK(c.externalAutoChanges()==1);
 }
 CASE("first_response_after_reconnect_is_baseline") {
  now_ms=5000;c.begin(&pump);ticks(c);
  pump.responding=false;now_ms+=15000;ticks(c);CHECK(!c.isHealthy());
  pump.target=166;pump.responding=true;now_ms+=4000;ticks(c,300,10);
  CHECK(c.isHealthy());CHECK(c.getState().targetTemp==19);CHECK(c.externalAutoChanges()==0);
 }
 // A fan command staged while the confirmation of our own setpoint or Auto
 // entry is on the wire must not make that change look like somebody else's.
 CASE("own_set_with_fan_staged_mid_poll_not_counted") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();CHECK(pump.sets==1);
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}   // SETTINGS requested, answer queued
  c.setFanSpeed(CN105_FAN_2);c.sendPendingChanges();ticks(c,300,10);
  CHECK(pump.target==176);CHECK(pump.sets==2);CHECK(c.externalAutoChanges()==0);
 }
 CASE("own_auto_entry_with_fan_staged_mid_poll_not_counted") {
  pump.mode=CN105_MODE_HEAT;now_ms=5000;c.begin(&pump);ticks(c);
  c.setMode(CN105_MODE_AUTO);c.sendPendingChanges();c.loop();CHECK(pump.sets==1);
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}
  c.setFanSpeed(CN105_FAN_2);c.sendPendingChanges();ticks(c,300,10);
  CHECK(pump.mode==CN105_MODE_AUTO);CHECK(pump.sets==2);CHECK(c.externalAutoChanges()==0);
 }
 // The unit reporting our own setpoint confirms it even with another field
 // staged — so a matching answer can never later read as a refusal.
 CASE("own_set_confirmed_with_fan_staged_mid_poll") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}
  c.setFanSpeed(CN105_FAN_2);c.loop();   // reads the SETTINGS answer; the fan is still staged
  CHECK(c.getState().targetTemp==24);CHECK(!c._wanted.hasTemp);CHECK(!c.refusedSetpoint(24));
 }
 CASE("unconfirmed_setpoint_not_resurrected_by_later_command") {
  // Heat mode, the unit holds 28.0 when asked for 30.0. Once the grace window
  // has passed, a later fan command must not bring the refused 30.0 back.
  pump.mode=CN105_MODE_HEAT;now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(30);c.sendPendingChanges();
  for(int i=0;i<1500;i++){c.loop();if(pump.target>184)pump.target=184;now_ms+=10;}
  CHECK(c.getEffectiveState().targetTemp==28);
  c.setFanSpeed(CN105_FAN_2);c.sendPendingChanges();
  for(int i=0;i<1000;i++){c.loop();CHECK(c.getEffectiveState().targetTemp==28);now_ms+=10;}
 }
 CASE("unconfirmed_fan_and_vane_not_resurrected_by_later_command") {
  // Unit ignores fan/vane edits (Pump always reports fan=Auto, vane=Auto).
  // Once the grace window expires, an unrelated setpoint edit must not
  // resurrect the stale wanted fan or vane values.
  pump.mode=CN105_MODE_DRY;now_ms=5000;c.begin(&pump);ticks(c);
  c.setFanSpeed(CN105_FAN_4);c.setVane(CN105_VANE_5);c.sendPendingChanges();
  for(int i=0;i<1500;i++){c.loop();now_ms+=10;}
  CHECK(c.getEffectiveState().fanSpeed==CN105_FAN_AUTO);
  CHECK(c.getEffectiveState().vane==CN105_VANE_AUTO);
  c.setTargetTemp(24);c.sendPendingChanges();
  for(int i=0;i<500;i++){
   c.loop();
   CHECK(c.getEffectiveState().fanSpeed==CN105_FAN_AUTO);
   CHECK(c.getEffectiveState().vane==CN105_VANE_AUTO);
   now_ms+=10;
  }
 }
 CASE("first_answer_after_reconnect_never_latches") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(18);c.sendPendingChanges();ticks(c,5,10);pump.target=166;   // unit holds 19.0
  pump.responding=false;now_ms+=15000;ticks(c);CHECK(!c.isHealthy());pump.responding=true;now_ms+=4000;ticks(c,300,10);
  CHECK(c.isHealthy());CHECK(!c._wanted.hasTemp);CHECK(!c.refusedSetpoint(18));
 }
 CASE("external_keepalive_does_not_starve_long_interval_polls") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  int before=pump.infos;CHECK(c.getState().roomTemp==21);
  for(int i=0;i<1200;i++){
   if(i%200==0)c.sendRemoteTemperature(27);
   c.loop();now_ms+=100;
  }
  CHECK(pump.infos>=before+15);CHECK(c.getState().roomTemp==27);CHECK(c.isHealthy());
 }
 CASE("frequent_set_commands_do_not_starve_long_interval_polls") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  int before=pump.infos;
  for(int i=0;i<1200;i++){
   if(i%200==0){c.setTargetTemp(24);c.sendPendingChanges();}
   c.loop();now_ms+=100;
  }
  CHECK(pump.infos>=before+15);CHECK(c.getState().targetTemp==24);CHECK(c.isHealthy());
 }
 CASE("long_interval_confirms_own_set_promptly") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();ticks(c,200,10);
  CHECK(c.getState().targetTemp==24);CHECK(c.externalAutoChanges()==0);
 }
 CASE("superseded_set_echo_still_belongs_to_transmitted_command") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}
  c.setTargetTemp(25);c.sendPendingChanges();c.loop();
  CHECK(c.externalAutoChanges()==0);CHECK(c.getEffectiveState().targetTemp==25);
  ticks(c,300,10);CHECK(c.getState().targetTemp==25);CHECK(c.externalAutoChanges()==0);
 }
 CASE("superseded_mode_echo_still_belongs_to_transmitted_command") {
  pump.mode=CN105_MODE_HEAT;now_ms=5000;c.begin(&pump);ticks(c);
  c.setMode(CN105_MODE_AUTO);c.sendPendingChanges();c.loop();
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}
  c.setMode(CN105_MODE_COOL);c.sendPendingChanges();c.loop();
  CHECK(c.externalAutoChanges()==0);CHECK(c.getEffectiveState().mode==CN105_MODE_COOL);
 }
 CASE("late_exact_confirmation_is_not_an_external_auto_change") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();
  int infos=pump.infos;while(pump.infos==infos){now_ms+=10;c.loop();}
  now_ms+=12000;c.loop();
  CHECK(c.getState().targetTemp==24);CHECK(c.externalAutoChanges()==0);
 }
 CASE("wall_change_after_clamped_answer_is_external_during_grace") {
  now_ms=5000;c.begin(&pump);ticks(c);
  c.setTargetTemp(24);c.sendPendingChanges();c.loop();pump.target=170;
  ticks(c,300,10);CHECK(c.getState().targetTemp==21);CHECK(c.externalAutoChanges()==0);
  c.setFanSpeed(CN105_FAN_2);c.sendPendingChanges();pump.target=166;ticks(c,300,10);
  CHECK(c.getState().targetTemp==19);CHECK(c.externalAutoChanges()==1);
 }
 CASE("own_power_does_not_hide_external_auto_mode_entry") {
  pump.mode=CN105_MODE_HEAT;pump.power=false;now_ms=5000;c.begin(&pump);ticks(c);
  c.setPower(true);c.sendPendingChanges();c.loop();pump.mode=CN105_MODE_AUTO;
  ticks(c,300,10);CHECK(c.externalAutoChanges()==1);
 }
 CASE("missing_diagnostic_bounds_power_off_at_long_poll_intervals") {
  for(uint32_t interval:{2000u,15000u,30000u})for(uint8_t missing:{CN105_INFO_SETTINGS,CN105_INFO_ROOMTEMP,CN105_INFO_ERRORCODE,CN105_INFO_STATUS,CN105_INFO_STANDBY}){
   Pump p;CN105Controller controller;now_ms=5000;p.missingInfo=missing;
   controller.setUpdateInterval(interval);controller.begin(&p);ticks(controller);
   CHECK(controller.isHealthy());controller.setPower(false);controller.sendPendingChanges();
   ticks(controller,400,10);CHECK(p.sets==1);CHECK(!p.power);
  }
 }
 CASE("slow_replies_within_deadline_keep_state_and_link") {
  for(uint32_t latency:{1200u,2000u}){Pump p;p.latencyMs=latency;CN105Controller k;now_ms=5000;k.begin(&p);
   ticks(k,4000,10);CHECK(p.connects==1);CHECK(k.isHealthy());CHECK(k.getState().roomTemp==21);CHECK(k._settingsBaselined);}
 }
 CASE("reply_inside_quiet_period_resumes_cycle") {
  now_ms=5000;pump.latencyMs=CN105_REPLY_DEADLINE_MS+300;c.begin(&pump);ticks(c,4000,10);
  CHECK(pump.connects==1);CHECK(c.getState().roomTemp==21);
  CHECK(std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_STANDBY)>0);
  CHECK(!c._errorPollDisabled);
 }
 CASE("reply_after_quiet_period_is_ignored") {
  now_ms=5000;pump.missingInfo=CN105_INFO_ROOMTEMP;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  c.setPower(false);c.sendPendingChanges();
  ticks(c,(CN105_REPLY_DEADLINE_MS+CN105_DEFER_DELAY+100)/10,10);CHECK(pump.sets==1);int infos=pump.infos;
  pump.packet(CN105_PKT_INFO_RESP,CN105_INFO_ROOMTEMP);c.loop();
  CHECK(pump.infos==infos);CHECK(!c._cycleRunning);
 }
 CASE("slow_cycle_yields_to_queued_command") {
  // A unit answering just under the deadline completes its cycles, but a
  // command must not wait for all five slow phases (past the UI grace).
  now_ms=5000;pump.latencyMs=2400;c.begin(&pump);ticks(c,400,10);CHECK(pump.sets==0);
  c.setPower(false);c.sendPendingChanges();uint32_t staged=now_ms;
  while(pump.sets==0&&now_ms-staged<20000){c.loop();now_ms+=10;}
  CHECK(pump.sets==1);CHECK(now_ms-staged<=CN105_REPLY_DEADLINE_MS+2400);
  int standby=std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_STANDBY);
  ticks(c,3000,10);CHECK(std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_STANDBY)>standby);
 }
 CASE("late_error_code_reply_reenables_diagnostics") {
  now_ms=5000;pump.missingInfo=CN105_INFO_ERRORCODE;c.begin(&pump);
  while(!c._errorPollDisabled&&now_ms<200000){c.loop();now_ms+=10;}
  CHECK(c._errorPollDisabled);
  pump.packet(CN105_PKT_INFO_RESP,CN105_INFO_ERRORCODE);c.loop();
  CHECK(!c._errorPollDisabled);
  pump.missingInfo=0;int n=std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_ERRORCODE);
  ticks(c,1000,10);CHECK(std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_ERRORCODE)>n);
 }
 CASE("reply_inside_quiet_period_of_other_type_is_ignored") {
  now_ms=5000;pump.missingInfo=CN105_INFO_ROOMTEMP;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  ticks(c,(CN105_REPLY_DEADLINE_MS+100)/10,10);int infos=pump.infos;
  pump.packet(CN105_PKT_INFO_RESP,CN105_INFO_SETTINGS);c.loop();
  CHECK(pump.infos==infos);CHECK(!c._cycleRunning&&c._replyDeferred);
 }
 CASE("mismatched_reply_does_not_advance_cycle") {
  now_ms=5000;c.begin(&pump);ticks(c);pump.missingInfo=CN105_INFO_ROOMTEMP;
  now_ms+=CN105_UPDATE_INTERVAL;c.loop();c.loop();
  int infos=pump.infos;CHECK(pump.infoTypes.back()==CN105_INFO_ROOMTEMP);
  pump.target=166;pump.packet(CN105_PKT_INFO_RESP,CN105_INFO_SETTINGS);c.loop();
  CHECK(pump.infos==infos);CHECK(c._cycleRunning&&c._awaitingResponse);
 }
 CASE("continuous_commands_allow_confirmation_and_diagnostics") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);int infos=pump.infos;
  for(int i=0;i<200;i++){
   c.setTargetTemp(i%2?24:25);c.sendPendingChanges();c.loop();now_ms+=100;
  }
  ticks(c,300,10);CHECK(c.getState().targetTemp==24);
  CHECK(pump.infos>=infos+25);CHECK(c.externalAutoChanges()==0);CHECK(c.isHealthy());
 }
 CASE("continuous_remote_feeds_allow_idle_diagnostic_polls") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);int infos=pump.infos;
  for(int i=0;i<1200;i++){c.sendRemoteTemperature(27);c.loop();now_ms+=100;}
  CHECK(pump.infos>=infos+15);CHECK(c.getState().roomTemp==27);CHECK(c.isHealthy());
 }
 CASE("idle_poll_cadence_remains_configurable") {
  now_ms=5000;c.setUpdateInterval(30000);c.begin(&pump);ticks(c);
  ticks(c,290,100);CHECK(pump.infos==5);
  ticks(c,20,100);CHECK(pump.infos==10);
 }
 CASE("diagnostic_soft_disable_preserves_later_phases") {
  now_ms=5000;pump.missingInfo=CN105_INFO_ERRORCODE;c.begin(&pump);ticks(c,3000,10);
  CHECK(std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_ERRORCODE)==3);
  CHECK(std::count(pump.infoTypes.begin(),pump.infoTypes.end(),CN105_INFO_STANDBY)>0);
  CHECK(c.isHealthy());
 }
 CASE("timeout_and_quiet_period_survive_clock_rollover") {
  now_ms=UINT32_MAX-700;pump.missingInfo=CN105_INFO_STANDBY;c.begin(&pump);ticks(c);
  c.setPower(false);c.sendPendingChanges();ticks(c,100,10);CHECK(pump.sets==0);
  ticks(c,330,10);CHECK(pump.sets==1);CHECK(!pump.power);
 }
 CASE("status_reply_decodes_power_and_energy") {
  // Bytes from a metering unit while heating: FC 62 01 30 10 06 00 00 00 01
  // 04 CB 0F EB ... = 1227 W, 407.5 kWh.
  now_ms=5000;pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);
  CN105State st=c.getState();
  CHECK(st.energyValid);CHECK(st.inputPowerW==1227);CHECK(fabsf(st.energyKwh-407.5f)<0.01f);
  // Standby: power falls but stays valid; the counter only moves forward.
  pump.watts=6;ticks(c,300,10);st=c.getState();
  CHECK(st.energyValid);CHECK(st.inputPowerW==6);CHECK(fabsf(st.energyKwh-407.5f)<0.01f);
  // A metering unit fully off can report 0 W; that is a reading, not "no meter".
  pump.watts=0;ticks(c,300,10);st=c.getState();
  CHECK(st.energyValid);CHECK(st.inputPowerW==0);CHECK(fabsf(st.energyKwh-407.5f)<0.01f);
  // The full 16-bit range of both fields.
  pump.watts=0xFFFF;pump.energy10=0xFFFF;ticks(c,300,10);st=c.getState();
  CHECK(st.inputPowerW==65535);CHECK(fabsf(st.energyKwh-6553.5f)<0.01f);
 }
 CASE("status_reply_without_metering_stays_invalid") {
  // Units without metering leave data[5:8] zero: never reported as 0 W.
  now_ms=5000;c.begin(&pump);ticks(c,300,10);
  CN105State st=c.getState();
  CHECK(c.isHealthy());CHECK(!st.energyValid);CHECK(st.inputPowerW==0);CHECK(st.energyKwh==0.0f);
 }
}
