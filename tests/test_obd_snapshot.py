"""Real passive decoders, captured wire data, source ages and refresh admission."""
import ctypes as c
import json
import unittest
from ha_json import HaJson
from test_udp import Codec
from test_elm import Monitor


class Target(c.Structure):
    _fields_ = [('id',c.c_uint16),('dlc',c.c_uint8)]


class ObdSnapshotTests(unittest.TestCase):
    def setUp(self):
        self.g=Codec('udp-info-test.dll'); self.lib=self.g.lib; self.ha=HaJson(self.lib)
        self.lib.gw_test_nvs_reset(); self.assertEqual(0,self.lib.gw_elm_init())
        self.lib.gw_obd_target.argtypes=[c.c_size_t]; self.lib.gw_obd_target.restype=c.POINTER(Target)
        self.lib.gw_obd_publish.argtypes=[c.c_uint16,c.c_char_p,c.c_size_t]
        self.lib.gw_obd_publish.restype=c.c_bool
        self.lib.gw_elm_monitor_reset.argtypes=[c.POINTER(Monitor),c.c_uint16,c.c_uint8]
        self.lib.gw_elm_monitor_feed.argtypes=[c.POINTER(Monitor),c.c_char_p,c.c_size_t]
        self.lib.cJSON_Parse.argtypes=[c.c_char_p]; self.lib.cJSON_Parse.restype=c.c_void_p
        self.lib.cJSON_Delete.argtypes=[c.c_void_p]
        self.lib.gw_elm_save.argtypes=[c.c_void_p,c.POINTER(c.c_char_p)]

    def publish(self,id,hexdata):
        data=bytes.fromhex(hexdata)
        return self.lib.gw_obd_publish(id,data,len(data))

    def values(self,**kwargs):
        for name,value in kwargs.items():self.assertEqual(value,self.g.read('obd.'+name),name)

    def save(self):
        tree=self.lib.cJSON_Parse(b'{"rev":1,"address":"00:10:CC:4F:36:03","address_type":"public"}')
        try:self.assertEqual(0,self.lib.gw_elm_save(tree,c.byref(c.c_char_p())))
        finally:self.lib.cJSON_Delete(tree)

    def event(self,n):self.g.set('elm.snapshot.requested',n,False); self.lib.gw_elm_refresh_poll()

    def test_exact_target_list_and_lengths_excludes_3f4(self):
        self.assertEqual([(0x543,4),(0x583,7),(0x522,8),(0x5C3,8),(0x5A3,8),(0x3A8,6),
                          (0x454,8),(0x3CE,8),(0x5A2,7),(0x5C1,8),(0x56E,6),(0x3A8,6)],
                         [(self.lib.gw_obd_target(i).contents.id,self.lib.gw_obd_target(i).contents.dlc) for i in range(12)])
        self.assertFalse(self.lib.gw_obd_target(12))
        for id,data in [(0x3F4,'01'*8),(0x543,'49617E200000'),(0x583,'0D0030200036')]:
            self.assertFalse(self.publish(id,data))

    def test_captured_energy_cell_soh_frames_use_dbc_units(self):
        # logs/obd_hscan1.csv; physical energy interpretation remains a candidate.
        self.assertTrue(self.publish(0x543,'49617E20'))
        self.values(energy_remaining_wh=25241,energy_total_wh=43387)
        self.assertTrue(self.publish(0x5A3,'1C780C3C500A3BB0'))
        self.values(cell_min_mv=3820,cell_max_mv=3860,cell_spread_mv=40,insulation_kohm=7288)
        self.assertTrue(self.publish(0x454,'0C40AB76C0002020'))
        self.values(soh_capacity_pct=91,soh_resistance_pct=91)

    def test_energy_scale_matches_dbc_and_phone_values_independently_of_extended_flag(self):
        import cantools
        from test_udp import ROOT
        message = cantools.database.load_file(str(ROOT/'dbc/opel_corsa_e_hscan1.dbc'), encoding='utf-8', strict=True).get_message_by_frame_id(0x543)
        # Heating capture: raw remaining 707, total 1009. The local scale also
        # applies when the documented extended flag differs from the capture.
        for wire in ['58617E20', '58717E20']:
            self.assertTrue(self.publish(0x543, wire))
            self.values(energy_remaining_wh=30401, energy_total_wh=43387)
            decoded = message.decode(bytes.fromhex(wire))
            self.assertEqual(30401, decoded['BmsRemainingBatteryEnergy'])
            self.assertEqual(43387, decoded['BmsTotalBatteryEnergy'])
            page = self.g.call(self.g.request('obd.get', {'page': 0}))['obd']['readings']
            self.assertEqual(30.401, page['energy_remaining_kwh']['value'])
            self.assertEqual(43.387, page['energy_total_kwh']['value'])

    def test_captured_temperatures_and_hvac_without_inventing_power(self):
        for id,data in [(0x583,'0D00302000366C'),(0x522,'3E00004030000FFE'),
                        (0x3CE,'4060A85EC20A2380'),(0x5A2,'283C20FE013162'),
                        (0x5C1,'00000000003132A1'),(0x56E,'F42000000000')]:
            self.assertTrue(self.publish(id,data),hex(id))
        self.values(battery_min_mc=8000,battery_average_mc=8000,dcdc_mc=22000,
                    hvac_upstream_mc=8000,heater_outlet_mc=44000,heater_setpoint_mc=47000,
                    evaporator_setpoint_mc=12000,evaporator_mc=12200,airflow_gps_x10=355,
                    coolant_mc=0,short_loop_mc=20000,inverter_mc=9000,stator_mc=10000,
                    compressor_current_ma=0)
        self.assertEqual(-999,self.g.read('obd.charge_remaining_min'))  # 0xFFE unavailable
        self.assertEqual(-999,self.g.read('charge.power_w'))
        self.assertEqual(8000,self.g.read('battery.min_mc'))

    def test_soc_source_is_separate_and_voltage_reaches_existing_phone_field(self):
        self.g.set('battery.soc_pct_x10',570,False)
        self.assertTrue(self.publish(0x5C3,'CF8032C30007D000'))
        self.values(soc_pct_x10=707,voltage_mv=415000)
        self.assertEqual(570,self.g.read('battery.soc_pct_x10'))
        self.assertEqual(415000,self.g.read('battery.voltage_mv'))
        state=self.g.call(self.g.request('state.get',{}))['state']
        self.assertEqual(415,state['voltage_v']['value'])

    def test_current_candidate_matches_screenshot_and_is_not_canonical_or_a_control_input(self):
        self.assertTrue(self.publish(0x5C3,'D480B7500007D000'))
        self.values(current_ma=18000,soc_pct_x10=848,voltage_mv=425000)
        state=json.loads(self.ha.state())
        self.assertEqual(18.0,state['obd_current_a'])
        self.assertEqual(-999,self.g.read('battery.current_ma'))
        self.g.advance(61000)
        self.assertFalse(self.publish(0x5C3,'0000B7500007D000'))
        self.values(current_ma=18000)
        self.assertEqual(61,json.loads(self.ha.diagnostics())['age_s']['obd_current_a'])
        self.assertTrue(self.publish(0x5C3,'D48003500007D000'))
        self.values(current_ma=0)

    def test_current_candidate_matches_every_heating_capture_frame_and_dbc(self):
        import csv
        import cantools
        from test_udp import ROOT
        message=cantools.database.load_file(str(ROOT/'dbc/opel_corsa_e_hscan1.dbc'),encoding='utf-8',strict=True).get_message_by_frame_id(0x5C3)
        values=[]
        with (ROOT/'logs/hscan_topeni_chlazeni.csv').open(newline='') as stream:
            for row in csv.DictReader(stream):
                if int(row['ID'],16)!=0x5C3:continue
                data=bytes(int(row[f'D{i}'],16) for i in range(1,9))
                self.assertTrue(self.lib.gw_obd_publish(0x5C3,data,len(data)))
                expected=(((data[1]&31)<<6)|(data[2]>>2))*400
                self.values(current_ma=expected)
                self.assertAlmostEqual(expected/1000,message.decode(data)['BatteryCurrentCandidate'])
                values.append(expected)
        self.assertEqual(85,len(values))
        self.assertEqual((800,28800),(min(values),max(values)))

    def test_signed_current_crosses_zero_and_reaches_phone_and_ha(self):
        import cantools
        from test_udp import ROOT
        message=cantools.database.load_file(str(ROOT/'dbc/opel_corsa_e_hscan1.dbc'),encoding='utf-8',strict=True).get_message_by_frame_id(0x5C3)
        # Fixed wire fixtures keep voltage=425 V and SOC=84.8% across both
        # sides of zero and the signed limits. Previously displayed 177.0
        # (unsigned raw 1770 at 0.1) becomes signed raw -278, i.e. -111.2 A.
        for wire,expected in [('D48007500007D000',400),('D48003500007D000',0),
                              ('D49FFF500007D000',-400),('D49BAB500007D000',-111200),
                              ('D49003500007D000',-409600),('D48FFF500007D000',409200)]:
            with self.subTest(wire=wire):
                self.assertTrue(self.publish(0x5C3,wire))
                self.values(current_ma=expected,voltage_mv=425000,soc_pct_x10=848)
                self.assertAlmostEqual(expected/1000,message.decode(bytes.fromhex(wire))['BatteryCurrentCandidate'])
                self.assertEqual(expected/1000,json.loads(self.ha.state())['obd_current_a'])
                page=self.g.call(self.g.request('obd.get',{'page':0}))['obd']['readings']
                self.assertEqual(expected/1000,page['current_a']['value'])
                self.assertEqual(-999,self.g.read('battery.current_ma'))

    def test_missing_or_unavailable_frames_keep_values_and_original_ages(self):
        self.publish(0x543,'49617E20'); self.publish(0x583,'0D00302000366C')
        self.g.advance(123000)
        for id,n in [(0x543,4),(0x583,7),(0x522,8),(0x5C3,8),(0x5A3,8),(0x454,8),
                     (0x3CE,8),(0x5A2,7),(0x5C1,8),(0x56E,6)]:
            self.assertFalse(self.publish(id,'00'*n))
            self.assertFalse(self.publish(id,'FF'*n))
        self.assertFalse(self.publish(0x543,'FFFF7E20'))  # remaining above total
        self.assertFalse(self.publish(0x583,'0D00FF2000366C'))
        self.values(energy_remaining_wh=25241,battery_min_mc=8000)
        diagnostics=json.loads(self.ha.diagnostics())['age_s']
        self.assertEqual(123,diagnostics['obd_energy_remaining_kwh'])
        self.assertEqual(123,diagnostics['obd_battery_min_c'])
        self.publish(0x583,'1400362000366C')
        diagnostics=json.loads(self.ha.diagnostics())['age_s']
        self.assertEqual(123,diagnostics['obd_energy_remaining_kwh'])
        self.assertEqual(0,diagnostics['obd_battery_min_c'])

    def test_dynamic_monitor_filter_handles_fragmented_frames_and_ignores_other_ids(self):
        for id,data in [(0x543,'49617E20'),(0x5C3,'CF8032C30007D000'),(0x56E,'F42000000000')]:
            m=Monitor();self.lib.gw_elm_monitor_reset(c.byref(m),id,len(data)//2)
            stream=('583 0D 00 30 20 00 36 6C\r'+f'{id:03X}'+data+'\rSTOPPED\r>').encode()
            for b in stream:self.lib.gw_elm_monitor_feed(c.byref(m),bytes([b]),1)
            self.assertTrue(m.ready);self.assertFalse(m.invalid);self.assertEqual(1,m.frames)
            self.assertEqual(bytes.fromhex(data),bytes(m.data)[:len(data)//2])
        self.lib.gw_elm_monitor_reset(c.byref(m),0x543,4)
        self.lib.gw_elm_monitor_feed(c.byref(m),b'543 49 61 7E\r',13)
        self.assertTrue(m.invalid)

    def test_refresh_events_coalesce_behind_manual_operation_and_are_not_replayed(self):
        self.save();self.assertEqual(0,self.lib.gw_elm_request(2))
        self.event(1);self.event(2);self.event(3)
        self.assertEqual(1,self.g.read('request.elm.generation'))
        self.assertEqual(0,self.g.read('elm.snapshot.consumed'))
        self.g.set('elm.completed',1,False);self.lib.gw_elm_refresh_poll()
        self.assertEqual(4,self.g.read('request.elm.operation'))
        self.assertEqual(2,self.g.read('request.elm.generation'))
        self.assertEqual(3,self.g.read('elm.snapshot.consumed'))
        self.g.set('elm.result',5,False);self.g.set('elm.completed',2,False)
        for _ in range(10):self.lib.gw_elm_refresh_poll()
        self.assertEqual(2,self.g.read('request.elm.generation'))
        self.event(4);self.assertEqual(3,self.g.read('request.elm.generation'))

    def test_no_adapter_skips_event_and_force_cannot_trigger_snapshot(self):
        self.event(1)
        self.assertEqual(1,self.g.read('elm.snapshot.consumed'))
        self.assertEqual(0,self.g.read('request.elm.generation'))
        self.save();self.g.set('elm.snapshot.requested',100,True);self.lib.gw_elm_refresh_poll()
        self.assertEqual(0,self.g.read('request.elm.generation'))

    def test_ota_and_sleep_handoffs_block_snapshot_admission(self):
        self.save()
        for signal in ['system.ota_active','request.network.suspend','elm.stack_active']:
            self.g.set(signal,1,False);self.event(1)
            self.assertEqual(0,self.g.read('request.elm.generation'),signal)
            self.g.set(signal,0,False)
        self.lib.gw_elm_refresh_poll()
        self.assertEqual(1,self.g.read('request.elm.generation'))

    def test_all_new_ha_fields_start_unavailable_and_samples_use_correct_scaling(self):
        state=json.loads(self.ha.state())
        obd={k:v for k,v in state.items() if k.startswith('obd_')}
        self.assertEqual(27,len(obd));self.assertTrue(all(v is None for v in obd.values()))
        self.publish(0x543,'49617E20');self.publish(0x583,'0D00302000366C')
        self.publish(0x56E,'F42119000000')  # 281 raw -> 28.1 A candidate
        state=json.loads(self.ha.state())
        self.assertEqual(25.241,state['obd_energy_remaining_kwh'])
        self.assertEqual(43.387,state['obd_energy_total_kwh'])
        self.assertEqual(8,state['obd_battery_min_c'])
        self.assertEqual(28.1,state['obd_compressor_current_a'])
        self.lib.gw_ha_entity_key.restype=c.c_char_p
        for i in range(self.lib.gw_ha_entity_count()):
            if self.lib.gw_ha_entity_key(i)==b'obd_energy_remaining_kwh':
                config=json.loads(self.ha.discovery(i,b'gw',b'gw/state',b'gw/status',b'v',b'123',30))
                self.assertNotIn('candidate',config['name'].lower())
                self.assertEqual('energy',config['device_class'])
                self.assertEqual('kWh',config['unit_of_measurement'])

    def test_ha_battery_temperature_precision_and_every_3ce_temperature(self):
        self.publish(0x3CE,'4060A85EC20A2380')
        state=json.loads(self.ha.state())
        expected={'obd_hvac_upstream_c':8,'obd_heater_outlet_c':44,
                  'obd_heater_setpoint_c':47,'obd_evaporator_setpoint_c':12,
                  'obd_evaporator_c':12.2}
        for key,value in expected.items():self.assertEqual(value,state[key],key)
        self.lib.gw_ha_entity_key.restype=c.c_char_p
        configs={}
        for i in range(self.lib.gw_ha_entity_count()):
            key=self.lib.gw_ha_entity_key(i).decode()
            config=json.loads(self.ha.discovery(i,b'gw',b'gw/state',b'gw/status',b'v',b'123',30))
            if config.get('device_class')=='temperature':
                self.assertEqual(1,config['suggested_display_precision'])
                self.assertEqual('°C',config['unit_of_measurement'])
            if key in expected or key in ('obd_battery_min_c','obd_battery_average_c','obd_cell_min_v','obd_cell_max_v'):
                configs[key]=config
        for key in expected:self.assertEqual('temperature',configs[key]['device_class'])
        for key in list(expected)+['obd_battery_min_c','obd_battery_average_c']:
            self.assertEqual(1,configs[key]['suggested_display_precision'])
        for key in ('obd_cell_min_v','obd_cell_max_v'):
            self.assertEqual(3,configs[key]['suggested_display_precision'])


if __name__=='__main__':unittest.main()
