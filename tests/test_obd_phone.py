"""Phone configuration retries and paged, passive varstore observations."""
import unittest
from test_udp import Codec, BOOT


class ObdPhoneTests(unittest.TestCase):
    def setUp(self):
        self.g = Codec('udp-info-test.dll')
        self.g.lib.gw_test_nvs_reset()
        self.assertEqual(0, self.g.lib.gw_elm_init())

    def call(self, op, args=None, **extra):
        r = self.g.request(op, args or {})
        r.update(extra)
        result = self.g.call(r)
        self.assertIsNotNone(result)
        return result

    def test_scan_retry_cannot_restart_finished_scan_and_boot_is_required(self):
        self.assertEqual(0, self.call('elm327.get')['elm327']['generation'])
        self.assertTrue(self.call('elm327.scan', {'generation': 0})['elm327']['busy'])
        self.assertEqual(1, self.call('elm327.scan', {'generation': 0})['elm327']['generation'])
        self.g.set('elm.completed', 1, force=False)
        result = self.call('elm327.scan', {'generation': 0})['elm327']
        self.assertFalse(result['busy'])
        self.assertEqual(1, result['generation'])
        self.assertEqual('wrong_boot', self.call('elm327.scan', {'generation': 1}, boot='f'*32)['error'])
        self.assertEqual('invalid_argument', self.call('elm327.scan', {'generation': -1})['error'])
        self.assertEqual('invalid_argument', self.call('elm327.scan', {'generation': 1, 'extra': 1})['error'])
        self.assertEqual(2, self.call('elm327.scan', {'generation': 1})['elm327']['generation'])

    def test_save_retry_and_conflict_preserve_adapter(self):
        args = dict(rev=1,address='00:10:CC:4F:36:03',address_type='public')
        self.assertEqual(2,self.call('elm327.set',args)['elm327']['rev'])
        self.assertEqual(2,self.call('elm327.set',args)['elm327']['rev'])
        self.assertEqual('settings_conflict',self.call('elm327.set',dict(args,address='00:10:CC:4F:36:04'))['error'])
        self.assertEqual('wrong_boot',self.call('elm327.set',args,boot='f'*32)['error'])
        self.assertEqual('00:10:CC:4F:36:03',self.call('elm327.get')['elm327']['address'])
        self.assertEqual(0,self.g.read('request.elm.generation'))

    def test_all_pages_keep_original_age_and_reads_never_start_ble(self):
        self.g.set('obd.current_ma',4500,force=False)
        self.g.set('obd.heater_outlet_mc',-6500,force=False)
        self.g.set('obd.cell_min_mv',3801,force=False)
        self.g.advance(600001)
        readings={}
        for page in range(5):
            data=self.call('obd.get',{'page':page})['obd']
            self.assertEqual((page,5),(data['page'],data['pages']))
            readings.update(data['readings'])
        self.assertEqual(27,len(readings))
        self.assertEqual({'value':4.5,'age_ms':600001},readings['current_a'])
        self.assertEqual(-6.5,readings['heater_outlet_c']['value'])
        self.assertEqual(3.801,readings['cell_min_v']['value'])
        self.assertIsNone(readings['energy_total_kwh']['value'])
        self.assertIsNone(readings['energy_total_kwh']['age_ms'])
        self.assertEqual(0,self.g.read('request.elm.generation'))
        self.assertEqual('invalid_argument',self.call('obd.get',{'page':5})['error'])

    def test_maximum_endpoints_scan_and_aged_pages_fit_one_datagram(self):
        self.g.lib.gw_udp_protocol_init(b'g'*80,BOOT.encode(),b'f'*80)
        self.g.set('elm.scan_count',6,force=False)
        for i in range(1,7):
            for suffix,value in [('hi16',0x1000+i),('lo32',0xCC4F3603),('type',1),('rssi_dbm',-127)]:
                self.g.set(f'elm.scan{i}.{suffix}',value,force=False)
        for name in self.g.ids:
            if name.startswith('obd.'):
                self.g.set(name,2147483647,force=False)
        self.g.advance(0xffffffff)
        for op,args in [('elm327.get',{})]+[('obd.get',{'page':p}) for p in range(5)]:
            self.call(op,args,gw='g'*80,client_session='a'*32,correlation_id=0xffffffff)


if __name__ == '__main__':
    unittest.main()
