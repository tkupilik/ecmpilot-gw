"""AP settings use the common UDP/BLE codec, without producing vehicle commands."""
import ctypes as c
import unittest
from test_udp import Codec
from test_settings import Settings

class AccessPointTests(unittest.TestCase):
    def setUp(self):
        self.g = Codec()
        self.lib = self.g.lib
        self.lib.gw_test_nvs_ap_password.argtypes = [c.c_char_p]
        self.lib.gw_test_nvs_reset()
        self.lib.gw_test_nvs_ap_password(b"initial-password")
        self.assertEqual(0, self.lib.gw_settings_init())
        self.original = self.get()

    def get(self):
        return self.g.call(self.g.request("wifi_ap.get", {}))["wifi_ap"]

    def save(self, **changes):
        desired = dict(self.original, **changes)
        return self.g.call(self.g.request("wifi_ap.set", desired))

    def test_defaults_and_capability(self):
        self.assertEqual("eCMPilot-B41555", self.original["ssid"])
        self.assertFalse(self.original["enabled"])
        self.assertTrue(self.original["auto_off"])
        self.assertIn("wifi_ap", self.g.call(self.g.request("info.get", {}))["info"]["fields"])

    def test_save_reboot_and_idempotent_retry_preserve_sta(self):
        settings = Settings(version=1, count=1)
        settings.networks[0].ssid = b"Home"; settings.networks[0].password = b"home-password"
        self.lib.gw_settings_save(c.byref(settings))
        desired = dict(self.original, enabled=True, ssid="My Corsa", password="new-password", auto_off=False)
        request = self.g.request("wifi_ap.set", desired)
        first = self.g.call(request)["wifi_ap"]
        self.assertNotEqual(self.original["rev"], first["rev"])
        self.assertEqual(first, self.g.call(request)["wifi_ap"])
        self.assertEqual(0, self.lib.gw_settings_init())
        self.assertEqual(first, self.get())
        self.lib.gw_settings_get(c.byref(settings))
        self.assertEqual(b"Home", settings.networks[0].ssid)
        self.assertEqual(b"home-password", settings.networks[0].password)
        self.assertEqual(0, self.g.read("request.vehicle.generation"))
        self.assertEqual(first, self.save(enabled=True, ssid="My Corsa", password="new-password", auto_off=False)["wifi_ap"])
        self.assertIn("error", self.save(ssid="Stale editor"))

    def test_disable_and_web_edits(self):
        saved = self.save(enabled=True)["wifi_ap"]
        self.original = saved
        self.assertFalse(self.save(enabled=False)["wifi_ap"]["enabled"])
        self.original = self.get()
        settings=Settings(); self.lib.gw_settings_get(c.byref(settings))
        self.lib.gw_settings_save_wifi_options(c.byref(settings),None,b"web-password",None,None)
        self.assertEqual("settings_conflict", self.save(ssid="Old phone editor")["error"])
        self.assertEqual("web-password", self.get()["password"])

    def test_validation_storage_failure_and_boot_fencing(self):
        for changes in ({"ssid":""},{"ssid":"a"*33},{"ssid":"x\ny"},{"password":"short"},
                        {"password":"x"*64},{"password":"non-ascii-\u010d"},{"enabled":1},{"auto_off":None},{"rev":0}, {"extra":True}):
            self.assertEqual("invalid_argument",self.save(**changes)["error"],changes.keys())
            self.assertEqual(self.original,self.get())
        self.lib.gw_test_nvs_fail_commit(1)
        self.assertEqual("storage_error",self.save(ssid="New name")["error"])
        self.assertEqual(self.original,self.get())
        self.lib.gw_test_nvs_fail_commit(0)
        request=self.g.request("wifi_ap.set",dict(self.original,enabled=True));request["boot"]="f"*32
        self.assertEqual("wrong_boot",self.g.call(request)["error"])

    def test_maximum_names_passwords_and_gateway_fit_one_packet(self):
        self.g.lib.gw_udp_protocol_init(b"g"*80,b"0"*32,b"f"*80)
        desired=dict(self.original,ssid="\u010d"*16,password="\\"*63)
        req=self.g.request("wifi_ap.set",desired);req["gw"]="g"*80;req["boot"]="0"*32
        result=self.g.call(req)
        self.assertIsNotNone(result)
        self.assertEqual(desired["ssid"],result["wifi_ap"]["ssid"])
