import ctypes as c
import unittest
from test_udp import Codec

class EnergyTests(unittest.TestCase):
    def setUp(self):
        self.g=Codec('udp-info-test.dll')
        self.g.lib.gw_obd_energy_init()
        self.g.lib.gw_obd_publish.argtypes=[c.c_uint16,c.c_char_p,c.c_size_t]
        self.g.lib.gw_obd_publish.restype=c.c_bool
    def frame(self,used,balance=None,recovered=127,extra=0x46,soe=565):
        if balance is None:balance=used
        data=bytes([used<<1,balance<<1,recovered<<1,extra,soe>>2,(soe&3)<<6])
        self.assertTrue(self.g.lib.gw_obd_publish(0x3a8,data,len(data)))
        return self.g.call(self.g.request('energy.get',{}))['energy']
    def test_first_sample_wrap_repeats_and_raw_research_fields(self):
        a=self.frame(126)
        self.assertFalse(a['continuous']);self.assertEqual(0,a['used_wh'])
        self.g.advance(500);b=self.frame(1)
        self.assertEqual(6,b['used_wh']);self.assertEqual(a['epoch'],b['epoch'])
        self.assertTrue(b['continuous']);self.assertEqual([1,1,127,70,565],b['raw'])
        self.g.advance(500);c=self.frame(1)
        self.assertEqual(6,c['used_wh']);self.assertGreater(c['sequence'],b['sequence'])
    def test_first_counter_is_bidirectional_and_second_is_gross_consumption(self):
        self.frame(20,20,1)
        self.g.advance(500);b=self.frame(18,21,126)
        self.assertEqual(2,b['used_wh']);self.assertEqual(6,b['recovered_wh'])
        self.assertEqual(-4,b['balance_wh'])
        self.assertEqual(0,b['balance_wh']-(b['used_wh']-b['recovered_wh']))
    def test_captured_regeneration_does_not_become_254_wh_used(self):
        self.frame(63,81,110)
        b=self.frame(62,81,109)
        self.assertEqual(-2,b['balance_wh'])
        self.assertEqual(0,b['used_wh'])
        self.assertEqual(2,b['recovered_wh'])
    def test_monotonic_counters_use_full_range_beyond_half_cycle(self):
        self.frame(10,10,110)
        b=self.frame(12,90,10)
        self.assertEqual(4,b['balance_wh'])
        self.assertEqual(160,b['used_wh'])
        self.assertEqual(200,b['recovered_wh'])
        c=self.frame(9,5,120)
        self.assertEqual(-2,c['balance_wh'])
        self.assertEqual(246,c['used_wh'])
        self.assertEqual(236,c['recovered_wh'])
    def test_signed_first_counter_wraps_in_both_directions(self):
        self.frame(126,126,1)
        b=self.frame(1,1,126)
        self.assertEqual(6,b['balance_wh'])
        c=self.frame(127,1,124)
        self.assertEqual(2,c['balance_wh'])
    def test_modulo_delta_has_no_inferred_power_or_reset_filter(self):
        self.frame(72)
        self.g.advance(500);b=self.frame(0)
        self.assertTrue(b['continuous']);self.assertEqual(112,b['used_wh'])
        self.g.advance(500);d=self.frame(1)
        self.assertTrue(d['continuous']);self.assertEqual(114,d['used_wh'])
    def test_long_gaps_and_invalid_frames_preserve_previous_sample(self):
        a=self.frame(10)
        self.g.advance(86_400_000);b=self.frame(12)
        self.assertEqual(b['epoch'],a['epoch']);self.assertEqual(4,b['used_wh'])
        for wire in (b'\x00'*6,b'\xff'*6):
            self.assertFalse(self.g.lib.gw_obd_publish(0x3a8,wire,len(wire)))
        self.g.advance(600_000);d=self.frame(13)
        self.assertEqual(d['epoch'],b['epoch']);self.assertTrue(d['continuous'])
        self.assertEqual(6,d['used_wh'])
    def test_same_timestamp_frames_are_each_extended(self):
        self.frame(126)
        self.assertEqual(6,self.frame(1)['used_wh'])
        self.assertEqual(8,self.frame(2)['used_wh'])
    def test_unknown_energy_is_not_zero_and_packet_fits(self):
        self.assertEqual({},self.g.call(self.g.request('energy.get',{}))['energy'])
        self.g.set('vehicle.odometer_km_x10',602980,False)
        a=self.frame(0,0,127)
        self.assertEqual(60298,a['odometer_km'])
        raw=self.g.raw(__import__('json').dumps(self.g.request('energy.get',{})).encode())
        self.assertLessEqual(len(raw),1024)
