#define CASE(name) if (!strcmp(argv[1], name))
static bool readFails(hap_char_t* hc){
 hap_status_t st=HAP_STATUS_SUCCESS;int r=power_meter_read_cb(hc,&st,nullptr,nullptr);
 CHECK((r==HAP_SUCCESS)==(st==HAP_STATUS_SUCCESS));
 if(r!=HAP_SUCCESS)CHECK(st==HAP_STATUS_COMM_ERR);   // the status controllers read as "unavailable"
 return r!=HAP_SUCCESS;
}
int main(int, char** argv) {
 Pump pump; CN105Controller c;
 hap_char_t watt{}, kwh{}, active{};
 s_watt=&watt;s_kwh=&kwh;s_statusActive=&active;
 CASE("reads_fail_until_the_first_reading") {
  // No link yet: 0 would read as a meter reset, so neither value is served.
  now_ms=5000;homekit_sync_power_meter(c);
  CHECK(readFails(&watt));CHECK(readFails(&kwh));CHECK(!readFails(&active));CHECK(!active.val.b);
  pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,300,10);homekit_sync_power_meter(c);   // past the 2 s sync throttle
  CHECK(!readFails(&watt));CHECK(!readFails(&kwh));CHECK(active.val.b);
  CHECK(watt.val.f==1227.0f);CHECK(fabsf(kwh.val.f-407.5f)<0.01f);
 }
 CASE("unit_without_metering_never_serves_zero") {
  now_ms=5000;c.begin(&pump);ticks(c,300,10);homekit_sync_power_meter(c);
  CHECK(c.isHealthy());CHECK(readFails(&watt));CHECK(readFails(&kwh));
  CHECK(!active.val.b);CHECK(watt.updates==0);CHECK(kwh.updates==0);
 }
 CASE("link_loss_holds_the_reading_and_clears_status_active") {
  now_ms=5000;pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(active.val.b);
  pump.responding=false;now_ms+=15000;ticks(c);homekit_sync_power_meter(c);
  CHECK(!c.isHealthy());CHECK(!active.val.b);
  // The last reading stays readable; it is StatusActive that marks it stale.
  CHECK(!readFails(&watt));CHECK(watt.val.f==1227.0f);CHECK(fabsf(kwh.val.f-407.5f)<0.01f);
  pump.responding=true;pump.watts=6;pump.energy10=4076;now_ms+=4000;ticks(c,300,10);homekit_sync_power_meter(c);
  CHECK(c.isHealthy());CHECK(active.val.b);CHECK(watt.val.f==6.0f);CHECK(fabsf(kwh.val.f-407.6f)<0.01f);
 }
 CASE("zero_watts_from_a_metering_unit_is_a_reading") {
  now_ms=5000;pump.watts=0;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(!readFails(&watt));CHECK(watt.val.f==0.0f);CHECK(active.val.b);
 }
 CASE("energy_total_is_saved_a_whole_kwh_at_a_time") {
  // Nothing saved yet: the first reading is stored at once.
  power_meter_load_saved();CHECK(!s_savedValid);
  now_ms=5000;pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(meterNvs["meterKwh10"]==4075);CHECK(meterNvsWrites==1);
  // 0.9 kWh later nothing is written; at 1 kWh it is.
  pump.energy10=4084;now_ms+=4000;ticks(c,300,10);homekit_sync_power_meter(c);CHECK(meterNvsWrites==1);
  pump.energy10=4085;now_ms+=4000;ticks(c,300,10);homekit_sync_power_meter(c);
  CHECK(meterNvsWrites==2);CHECK(meterNvs["meterKwh10"]==4085);
  // The next boot starts from the saved total, not 0.
  s_savedValid=false;s_savedTenths=0;power_meter_load_saved();CHECK(s_savedValid);CHECK(s_savedTenths==4085);
 }
 CASE("another_units_lower_total_replaces_the_saved_one") {
  meterNvs["meterKwh10"]=4075;power_meter_load_saved();
  now_ms=5000;pump.watts=300;pump.energy10=120;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(meterNvs["meterKwh10"]==120);CHECK(fabsf(kwh.val.f-12.0f)<0.01f);
 }
 CASE("unit_without_metering_saves_nothing") {
  now_ms=5000;c.begin(&pump);ticks(c,300,10);homekit_sync_power_meter(c);
  CHECK(meterNvsWrites==0);CHECK(!meterNvs.count("meterKwh10"));
 }
 CASE("storage_failure_does_not_stop_the_readings") {
  meterNvsFails=true;power_meter_load_saved();CHECK(!s_savedValid);
  now_ms=5000;pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(!readFails(&kwh));CHECK(fabsf(kwh.val.f-407.5f)<0.01f);CHECK(meterNvsWrites==0);
 }
 CASE("not_built_is_a_no_op") {
  s_watt=s_kwh=s_statusActive=nullptr;
  now_ms=5000;pump.watts=1227;pump.energy10=4075;c.begin(&pump);ticks(c,100,10);homekit_sync_power_meter(c);
  CHECK(watt.updates==0);CHECK(active.updates==0);
 }
}
