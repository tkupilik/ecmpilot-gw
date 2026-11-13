"""Reconnect/control packets after a rejected large publication must stay valid."""
import ctypes as c
import unittest
from test_udp import ROOT


class MqttWireTests(unittest.TestCase):
    def test_reproduce_old_connect_corruption_and_verify_nonfragmenting_buffer(self):
        lib=c.CDLL(str(ROOT/'build-host-tests/mqtt-wire/mqtt-wire-test.dll'))
        lib.mqtt_wire_backpressure.argtypes=[c.c_uint]
        lib.mqtt_wire_backpressure.restype=c.c_uint
        old=lib.mqtt_wire_backpressure(1024)
        self.assertEqual(7,old&7)  # two packets admitted, third rejected
        self.assertTrue(old&32)   # SDK retains rejected packet's fragment length
        self.assertFalse(old&8)   # CONNECT claims more bytes than actually sent
        self.assertFalse(old&16)  # same problem affects PINGREQ
        fixed=lib.mqtt_wire_backpressure(3072+5)
        self.assertEqual(31,fixed)  # real backpressure, valid CONNECT and PINGREQ

    def test_production_buffer_and_enqueue_guard_keep_sdk_unfragmented(self):
        source=(ROOT/'main/ha_bridge.c').read_text()
        self.assertRegex(source,r'\.buffer\.out_size\s*=\s*GW_MQTT_OUTPUT_BYTES')
        lib=c.CDLL(str(ROOT/'build-host-tests/udp-test.dll'))
        lib.gw_mqtt_publication_fits.argtypes=[c.c_size_t,c.c_size_t,c.c_int]
        lib.gw_mqtt_publication_fits.restype=c.c_bool
        self.assertTrue(lib.gw_mqtt_publication_fits(80,2500,1))
        self.assertTrue(lib.gw_mqtt_publication_fits(63,3000,1))
        self.assertFalse(lib.gw_mqtt_publication_fits(64,3000,1))
        self.assertFalse(lib.gw_mqtt_publication_fits(0,10,1))
        self.assertFalse(lib.gw_mqtt_publication_fits(20,10,3))
        self.assertFalse(lib.gw_mqtt_publication_fits(20,2**64-1,1))
        publisher=source.split('static void publisher(',1)[1]
        self.assertNotIn('esp_mqtt_client_enqueue(',publisher)


if __name__=='__main__':unittest.main()
