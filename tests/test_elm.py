"""Exercise the real ELM parser, request admission and NVS-backed adapter selection."""
import ctypes as c
import json
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]


class Response(c.Structure):
    _fields_ = [('text', c.c_char * 512), ('used', c.c_size_t), ('ready', c.c_bool),
                ('overflow', c.c_bool), ('invalid', c.c_bool), ('reset_banner', c.c_bool),
                ('invalid_byte', c.c_uint8), ('reset_nuls', c.c_uint16)]


class Monitor(c.Structure):
    _fields_ = [('line', c.c_char*64), ('used', c.c_size_t), ('frames', c.c_uint32),
                ('data', c.c_uint8*8), ('adapter_error', c.c_uint8), ('invalid_byte', c.c_uint8),
                ('ready', c.c_bool), ('overflow', c.c_bool), ('invalid', c.c_bool),
                ('id',c.c_uint16),('dlc',c.c_uint8),('filter',c.c_uint16),
                ('mask',c.c_uint16),('grouped',c.c_bool)]


class ElmTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib = c.CDLL(str(ROOT / 'build-host-tests/udp-test.dll'))
        lib = cls.lib
        lib.gw_elm_temperature.argtypes = [c.c_char_p, c.POINTER(c.c_int32), c.POINTER(c.c_uint8)]
        lib.gw_elm_response_feed.argtypes = [c.POINTER(Response), c.c_char_p, c.c_size_t]
        lib.gw_elm_response_reset.argtypes = [c.POINTER(Response)]
        lib.gw_elm_response_ok.argtypes = [c.c_char_p]
        lib.gw_elm_response_identified.argtypes = [c.c_char_p]
        lib.gw_elm_adapter_error.argtypes = [c.c_char_p]
        lib.gw_elm_monitor_feed.argtypes = [c.POINTER(Monitor), c.c_char_p, c.c_size_t]
        lib.gw_elm_hscan_temperature.argtypes = [c.POINTER(c.c_uint8), c.POINTER(c.c_int32)]
        lib.gw_elm_hscan_temperature.restype = c.c_bool
        lib.gw_elm_response_ok.restype = lib.gw_elm_response_identified.restype = c.c_bool
        lib.varstore_force.argtypes = [c.c_size_t, c.c_bool, c.c_int32]
        lib.gw_test_set_time.argtypes = [c.c_uint64]
        lib.cJSON_Parse.argtypes = [c.c_char_p]
        lib.cJSON_Parse.restype = c.c_void_p
        lib.cJSON_Delete.argtypes = [c.c_void_p]
        lib.cJSON_PrintUnformatted.argtypes = [c.c_void_p]
        lib.cJSON_PrintUnformatted.restype = c.c_void_p
        lib.cJSON_free.argtypes = [c.c_void_p]
        lib.gw_elm_json.restype = c.c_void_p
        lib.gw_elm_save.argtypes = [c.c_void_p, c.POINTER(c.c_char_p)]
        enum = (ROOT / 'main/process_data.h').read_text().split('typedef enum {', 1)[1].split('} gw_variable_id_t', 1)[0]
        cls.ids = {name: i for i, name in enumerate(re.findall(r'\bGW_VAR_[A-Z0-9_]+\b', enum))}

    def setUp(self):
        self.lib.gw_test_nvs_reset()
        self.lib.gw_test_set_time(0)
        self.lib.gw_process_data_init()
        self.assertEqual(0, self.lib.gw_elm_init())

    def status(self):
        tree = self.lib.gw_elm_json()
        text = self.lib.cJSON_PrintUnformatted(tree)
        try:
            return json.loads(c.string_at(text))
        finally:
            self.lib.cJSON_free(text)
            self.lib.cJSON_Delete(tree)

    def save(self, **kwargs):
        value = dict(rev=self.status()['rev'], address='00:10:CC:4F:36:03', address_type='public')
        value.update(kwargs)
        tree = self.lib.cJSON_Parse(json.dumps(value).encode())
        reason = c.c_char_p()
        try:
            result = self.lib.gw_elm_save(tree, c.byref(reason))
            return result, reason.value
        finally:
            self.lib.cJSON_Delete(tree)

    def parse(self, text):
        temperature, nrc = c.c_int32(-999999), c.c_uint8(0)
        result = self.lib.gw_elm_temperature(text.encode(), c.byref(temperature), c.byref(nrc))
        return result, temperature.value, nrc.value

    def test_fragmented_ble_notifications_and_prompt(self):
        response = Response()
        self.lib.gw_elm_response_reset(c.byref(response))
        for part in [b'694 04 62 D', b'8 7D 2', b'E 00 00 00\r', b'\r>']:
            self.lib.gw_elm_response_feed(c.byref(response), part, len(part))
        self.assertTrue(response.ready)
        self.assertFalse(response.overflow)
        self.assertEqual((2, 6000, 0), self.parse(response.text.decode()))

    def test_identity_echo_and_complete_ok_lines(self):
        self.assertTrue(self.lib.gw_elm_response_identified(b'ATI\rELM327 v1.5\r\r>'))
        self.assertTrue(self.lib.gw_elm_response_ok(b'ATE0\rOK\r>'))
        self.assertFalse(self.lib.gw_elm_response_ok(b'NOT_OK\r>'))
        self.assertFalse(self.lib.gw_elm_response_ok(b'?\r>'))

    def test_reply_address_did_length_padding_and_unavailable(self):
        self.assertEqual((2, -40000, 0), self.parse('6940462D87D00000000\r>'))
        self.assertEqual((2, 125000, 0), self.parse('694 04 62 D8 7D A5\r>'))
        for text in ['6950462D87D2E', '6940462D8172E', 'NO DATA']:
            self.assertEqual(3, self.parse(text)[0])
        for text in ['694 04 62 D8 7D', '694 05 62 D8 7D 2E 00', '694 04 62 D8 7D FF',
                     '694 04 62 D8 7D A6', '694 04 62 D8 7D XX', '694 10 09 62 D8 7D 2E']:
            self.assertEqual((9, -999999, 0), self.parse(text), text)

    def test_negative_pending_final_and_adapter_errors(self):
        self.assertEqual((8, -999999, 0x22), self.parse('694 03 7F 22 22\r>'))
        self.assertEqual((4, -999999, 0x78), self.parse('694 03 7F 22 78\r>'))
        self.assertEqual((2, 6000, 0), self.parse('694 03 7F 22 78\r694 04 62 D8 7D 2E\r>'))
        for text in ['BUFFER FULL', '?', 'CAN ERROR', 'STOPPED', 'UNABLE TO CONNECT']:
            self.assertEqual(7, self.parse(text)[0], text)

    def test_bounded_buffer_rejects_overflow_and_binary(self):
        for data in [b'A' * 600, b'\0']:
            response = Response()
            self.lib.gw_elm_response_reset(c.byref(response))
            self.lib.gw_elm_response_feed(c.byref(response), data, len(data))
            self.assertEqual(len(data) > 511, response.overflow)
            self.assertEqual(data == b'\0', response.invalid)
            self.assertLessEqual(response.used, 511)

    def test_reset_nul_padding_is_bounded_and_only_allowed_for_atz(self):
        response = Response(reset_banner=True)
        for data in [b'ATZ\r\0\0', b'ELM327 v1.5\r\r>\0']:
            self.lib.gw_elm_response_feed(c.byref(response), data, len(data))
        self.assertTrue(response.ready)
        self.assertFalse(response.overflow or response.invalid)
        self.assertEqual(2, response.reset_nuls)
        self.assertTrue(self.lib.gw_elm_response_identified(response.text))
        for reset, data, bad_byte in [(True, b'\0'*17, 0), (True, b'\xff', 255),
                                       (False, b'694 04 62 D8\0 7D 2E\r>', 0)]:
            response = Response(reset_banner=reset)
            self.lib.gw_elm_response_feed(c.byref(response), data, len(data))
            self.assertTrue(response.invalid)
            self.assertFalse(response.overflow or response.ready)
            self.assertEqual(bad_byte, response.invalid_byte)

    def test_prompt_ends_response_before_trailing_notification_padding(self):
        response = Response()
        data = b'OK\r>\0\xff' + b'A'*600
        self.lib.gw_elm_response_feed(c.byref(response), data, len(data))
        self.assertEqual(b'OK\r>', response.text)
        self.assertTrue(response.ready)
        self.assertFalse(response.overflow or response.invalid)

    def test_monitor_stream_fragments_counts_frames_without_accumulating_capture(self):
        monitor = Monitor()
        text = b'ATMA\r583 0D 00 30 20 00 36 6C\r\n' * 300
        for offset in range(0,len(text),11):
            part = text[offset:offset+11]
            self.lib.gw_elm_monitor_feed(c.byref(monitor),part,len(part))
        self.assertEqual(300, monitor.frames)
        self.assertEqual(bytes.fromhex('0D 00 30 20 00 36 6C'), bytes(monitor.data)[:7])
        self.assertFalse(monitor.overflow or monitor.invalid or monitor.ready)
        data=b'STOPPED\r>\0'
        self.lib.gw_elm_monitor_feed(c.byref(monitor),data,len(data))
        self.assertTrue(monitor.ready)
        self.assertEqual(0,monitor.adapter_error)

    def test_monitor_ignores_other_ids_and_rejects_wrong_dlc_or_binary(self):
        for text in [b'583 00 00\r', b'5830000302000366C00\r', b'583 0X 00 30 20 00 36 6C\r', b'\xfc']:
            monitor=Monitor()
            self.lib.gw_elm_monitor_feed(c.byref(monitor),text,len(text))
            self.assertTrue(monitor.invalid,text)
            self.assertEqual(0,monitor.frames)
        monitor=Monitor()
        data=b'584 0D 00 30 20 00 36 6C\r5830D00302000366C\r>'
        self.lib.gw_elm_monitor_feed(c.byref(monitor),data,len(data))
        self.assertEqual(1,monitor.frames)
        self.assertTrue(monitor.ready)
        self.assertFalse(monitor.invalid)

    def test_monitor_reports_adapter_errors_and_bounds_line_length(self):
        for data,code in [(b'CAN ERROR\r>',1),(b'BUFFER FULL\r>',3),(b'?\r>',6)]:
            monitor=Monitor()
            self.lib.gw_elm_monitor_feed(c.byref(monitor),data,len(data))
            self.assertEqual(code,monitor.adapter_error)
        monitor=Monitor()
        data=b'A'*100
        self.lib.gw_elm_monitor_feed(c.byref(monitor),data,len(data))
        self.assertTrue(monitor.overflow)
        self.assertLessEqual(monitor.used,63)

    def test_hscan_temperature_candidate_uses_third_byte_and_availability_gate(self):
        for raw,expected in [('0D00302000366C',8000),('1400362000366C',14000),('0D00002000366C',-40000)]:
            data=(c.c_uint8*7).from_buffer_copy(bytes.fromhex(raw))
            value=c.c_int32(-999999)
            self.assertTrue(self.lib.gw_elm_hscan_temperature(data,c.byref(value)))
            self.assertEqual(expected,value.value)
        for raw in ['00000000000000','FFFFFFFFFFFFFF','0D00FF2000366C','0D00302000006C','0D003020003600']:
            data=(c.c_uint8*7).from_buffer_copy(bytes.fromhex(raw))
            value=c.c_int32(-999999)
            self.assertFalse(self.lib.gw_elm_hscan_temperature(data,c.byref(value)))
            self.assertEqual(-999999,value.value)

    def test_passive_monitor_admission_requires_adapter_and_remains_single_owner(self):
        self.assertNotEqual(0,self.lib.gw_elm_request(3))
        self.assertEqual(0,self.save()[0])
        self.assertEqual(0,self.lib.gw_elm_request(3))
        self.assertEqual(3,self.status()['operation'])
        self.assertNotEqual(0,self.lib.gw_elm_request(2))
        self.assertNotEqual(0,self.lib.gw_elm_request(3))
        self.assertIsNone(self.status()['hscan_frame'])
        self.assertIsNone(self.status()['hscan_temperature_mc'])

    def test_adapter_errors_are_distinct_from_ecu_negative_responses(self):
        for code, text in enumerate(['CAN ERROR','BUS BUSY','BUFFER FULL','STOPPED','UNABLE TO CONNECT','?','DATA ERROR','BUS ERROR'],1):
            self.assertEqual(code,self.lib.gw_elm_adapter_error((text+'\r>').encode()))
        self.assertEqual(0,self.lib.gw_elm_adapter_error(b'694 03 7F 22 22\r>'))

    def test_configuration_persists_and_uses_revisions(self):
        self.assertEqual('', self.status()['address'])
        self.assertEqual((0, None), self.save())
        self.assertEqual('00:10:CC:4F:36:03', self.status()['address'])
        self.assertEqual(2, self.status()['rev'])
        self.assertEqual((0, None), self.save(rev=1))  # lost acknowledgement: same save is idempotent
        self.assertEqual(2, self.status()['rev'])
        self.assertEqual(b'settings_conflict', self.save(rev=1, address='00:10:CC:4F:36:04')[1])
        self.assertEqual(0, self.lib.gw_elm_init())
        self.assertEqual('00:10:CC:4F:36:03', self.status()['address'])

    def test_invalid_configuration_and_commit_failure_keep_previous(self):
        self.assertEqual(0, self.save()[0])
        previous = self.status()
        for kwargs in [dict(address='OBDII'), dict(address='00:00:00:00:00:00'),
                       dict(address='FF:FF:FF:FF:FF:FF'), dict(address_type='classic'), dict(rev=2.5)]:
            self.assertNotEqual(0, self.save(**kwargs)[0])
        self.lib.gw_test_nvs_fail_commit(1)
        self.assertEqual(b'storage_error', self.save(address='00:10:CC:4F:36:04')[1])
        self.assertEqual(previous['address'], self.status()['address'])
        self.assertEqual(previous['rev'], self.status()['rev'])

    def test_manual_requests_busy_and_force_cannot_launch_a_test(self):
        self.assertNotEqual(0, self.lib.gw_elm_request(2))  # no selection
        self.assertEqual(0, self.save()[0])
        self.lib.varstore_force(self.ids['GW_VAR_REQUEST_ELM_GENERATION'], True, 99)
        self.assertEqual(0, self.status()['request'])
        self.assertEqual(0, self.lib.gw_elm_request(2))
        self.assertTrue(self.status()['busy'])
        self.assertEqual(1, self.status()['request'])
        self.assertNotEqual(0, self.lib.gw_elm_request(1))
        self.assertEqual(b'elm_busy', self.save()[1])

    def test_scan_does_not_require_selection_and_ota_sleep_handoff_block_admission(self):
        for signal in ['GW_VAR_OTA_ACTIVE', 'GW_VAR_REQUEST_NETWORK_SUSPEND']:
            self.lib.varstore_write(self.ids[signal], 1)
            self.assertNotEqual(0, self.lib.gw_elm_request(1))
            self.lib.varstore_write(self.ids[signal], 0)
        self.assertEqual(0, self.lib.gw_elm_request(1))
        self.assertEqual(1, self.status()['request'])


if __name__ == '__main__':
    unittest.main()
