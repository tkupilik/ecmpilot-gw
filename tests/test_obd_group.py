"""Exercise real grouped UART parsing and collection with recorded HSCAN frames."""
import collections
import csv
import ctypes as c
from pathlib import Path
import unittest

from test_elm import Monitor
from test_udp import Codec, ROOT


class Window(c.Structure):
    _fields_ = [('filter', c.c_uint16), ('mask', c.c_uint16), ('slots', c.c_uint16)]


class Capture(c.Structure):
    _fields_ = [('seen', c.c_uint16), ('usable', c.c_uint16)]


class GroupTests(unittest.TestCase):
    def setUp(self):
        self.g = Codec('udp-info-test.dll')
        self.lib = self.g.lib
        self.lib.gw_obd_window.argtypes = [c.c_size_t]
        self.lib.gw_obd_window.restype = c.POINTER(Window)
        self.lib.gw_obd_capture.argtypes = [c.POINTER(Window), c.POINTER(Capture),
                                          c.c_uint16, c.c_char_p, c.c_size_t]
        self.lib.gw_obd_capture.restype = c.c_uint16
        self.lib.gw_elm_monitor_group_reset.argtypes = [c.POINTER(Monitor), c.c_uint16, c.c_uint16]
        self.lib.gw_elm_monitor_feed.argtypes = [c.POINTER(Monitor), c.c_char_p, c.c_size_t]
        self.lib.gw_obd_energy_init()

    def take(self, window, capture, id, data):
        return self.lib.gw_obd_capture(window, c.byref(capture), id, data, len(data))

    def test_windows_cover_all_original_slots_and_keep_energy_twice(self):
        windows = [self.lib.gw_obd_window(i).contents for i in range(6)]
        self.assertFalse(self.lib.gw_obd_window(6))
        self.assertEqual((0x500, 0x71c, 0x31f),
                         (windows[0].filter, windows[0].mask, windows[0].slots))
        seen = 0
        for w in windows:
            self.assertFalse(seen & w.slots)
            seen |= w.slots
        self.assertEqual(0xfff, seen)
        self.assertEqual([(0x3a8, 1 << 5), (0x3a8, 1 << 11)],
                         [(w.filter, w.slots) for w in windows if w.filter == 0x3a8])

    def test_fragmented_mixed_ids_and_dlcs_ignore_extras_and_duplicates(self):
        window = self.lib.gw_obd_window(0)
        capture = Capture()
        monitor = Monitor()
        self.lib.gw_elm_monitor_group_reset(c.byref(monitor), 0x500, 0x71c)
        # Includes matching-but-unrequested 563/5E2, unrelated 3A8, repeated 543,
        # and a final prompt. No capture-sized buffer is used by the C parser.
        frames = [(0x563, b'\x01'*8), (0x543, bytes.fromhex('49617E20')),
                  (0x543, bytes.fromhex('58617E20')), (0x583, bytes.fromhex('0D00302000366C')),
                  (0x522, bytes.fromhex('3E00004030000FFE')),
                  (0x5c3, bytes.fromhex('D480B75000070000')),
                  (0x5a3, bytes.fromhex('1C780C3C500A3BB0')),
                  (0x5a2, bytes.fromhex('283C20FE013162')),
                  (0x5c1, bytes.fromhex('00000000003132A1')),
                  (0x5e2, b'\x01'*8), (0x3a8, b'\x01'*6)]
        for id, data in frames:
            line = f'{id:03X} '.encode() + data.hex(' ').upper().encode() + b'\r\n'
            before = monitor.frames
            for byte in line:
                old = monitor.frames
                self.lib.gw_elm_monitor_feed(c.byref(monitor), bytes([byte]), 1)
                if monitor.frames != old:
                    raw = bytes(monitor.data)[:monitor.dlc]
                    self.take(window, capture, monitor.id, raw)
            self.assertFalse(monitor.invalid)
            self.assertEqual(before + (id != 0x3a8), monitor.frames)
        self.assertEqual(0x31f, capture.seen)
        self.assertEqual(0x31f, capture.usable)
        self.assertEqual(25241, self.g.read('obd.energy_remaining_wh'))
        self.lib.gw_elm_monitor_feed(c.byref(monitor), b'STOPPED\r>', 9)
        self.assertTrue(monitor.ready)
        self.assertFalse(monitor.invalid)
        self.assertEqual(0, monitor.adapter_error)

    def test_unavailable_or_wrong_dlc_completes_only_its_own_slot(self):
        window = self.lib.gw_obd_window(0)
        capture = Capture()
        # Decode a good value first; an unavailable frame must neither refresh
        # that value nor keep the receive window open waiting for another one.
        self.take(window, Capture(), 0x543, bytes.fromhex('49617E20'))
        self.assertEqual(1, self.take(window, capture, 0x543, b'\0'*4))
        self.assertEqual(1, capture.seen)
        self.assertEqual(0, capture.usable)
        self.assertEqual(0, self.take(window, capture, 0x543, bytes.fromhex('58617E20')))
        self.assertEqual(25241, self.g.read('obd.energy_remaining_wh'))
        self.assertEqual(2, self.take(window, capture, 0x583, b'\x01'*6))
        self.assertEqual(3, capture.seen)
        self.assertEqual(0, capture.usable)
        for id, length in [(0x522,8),(0x5c3,8),(0x5a3,8),(0x5a2,7),(0x5c1,8)]:
            self.take(window, capture, id, b'\0'*length)
        self.assertEqual(window.contents.slots, capture.seen)
        self.assertEqual(0, capture.usable)

    def test_energy_duplicate_is_ignored_within_window_but_second_window_samples(self):
        first, second = self.lib.gw_obd_window(1), self.lib.gw_obd_window(5)
        capture = Capture()
        self.assertEqual(1 << 5, self.take(first, capture, 0x3a8, b'\x20\x40\x80\x01\x01\x01'))
        seq = self.g.read('obd.energy.sequence')
        self.assertEqual(0, self.take(first, capture, 0x3a8, b'\x22\x42\x7e\x01\x01\x01'))
        self.assertEqual(seq, self.g.read('obd.energy.sequence'))
        self.assertEqual(1 << 11, self.take(second, Capture(), 0x3a8, b'\x22\x42\x7e\x01\x01\x01'))
        self.assertEqual(seq+2, self.g.read('obd.energy.sequence'))

    def test_recorded_logs_collect_slow_group_in_one_second_with_little_extra_traffic(self):
        for name in ['hscan_topeni_chlazeni.csv', 'obd_hscan1.csv']:
            with self.subTest(name=name):
                window = self.lib.gw_obd_window(0)
                capture = Capture()
                counts = collections.Counter()
                first = last = completed = None
                with (ROOT/'logs'/name).open(newline='') as stream:
                    for row in csv.DictReader(stream):
                        stamp, id = int(row['Time Stamp']), int(row['ID'], 16)
                        if first is None: first = stamp
                        last = stamp
                        if id & window.contents.mask != window.contents.filter: continue
                        counts[id] += 1
                        length = int(row['LEN'])
                        data = bytes(int(row[f'D{i}'], 16) for i in range(1, length+1))
                        self.take(window, capture, id, data)
                        if capture.seen == window.contents.slots and completed is None: completed = stamp
                self.assertIsNotNone(completed)
                self.assertLessEqual(completed-first, 1_002_000)
                self.assertEqual(0x31f, capture.usable)
                self.assertEqual({0x522,0x543,0x563,0x583,0x5a2,0x5a3,0x5c1,0x5c3,0x5e2},set(counts))
                self.assertLess(sum(counts.values())/((last-first)/1e6),11)


if __name__ == '__main__':
    unittest.main()
