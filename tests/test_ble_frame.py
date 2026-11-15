"""Bounded BLE reassembly, including a full JSON-size payload at the minimum MTU."""
import ctypes as C
from pathlib import Path
import unittest

class Frame(C.Structure):
    _fields_ = [('token',C.c_uint16),('total',C.c_uint16),('used',C.c_uint16),
                ('touched',C.c_uint64),('active',C.c_bool),('complete',C.c_bool),('bytes',C.c_char*1025)]

class BleFrameTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib=C.CDLL(str(Path(__file__).resolve().parents[1]/'build-host-tests/udp-test.dll'))
        cls.lib.gw_ble_frame_feed.argtypes=[C.POINTER(Frame),C.c_void_p,C.c_size_t,C.c_uint64]
        cls.lib.gw_ble_frame_feed.restype=C.c_bool
        cls.lib.gw_ble_frame_expire.argtypes=[C.POINTER(Frame),C.c_uint64]
        cls.lib.gw_ble_frame_expire.restype=C.c_bool
        cls.lib.gw_ble_frame_encode.argtypes=[C.c_void_p,C.c_size_t,C.c_void_p,C.c_uint16,C.c_uint16,C.c_uint16]
        cls.lib.gw_ble_frame_encode.restype=C.c_size_t
    def packet(self,message,offset,token=65535,capacity=20):
        out=C.create_string_buffer(180)
        n=self.lib.gw_ble_frame_encode(out,capacity,message,len(message),token,offset)
        return out.raw[:n]
    def feed(self,f,p,t=0):
        return self.lib.gw_ble_frame_feed(C.byref(f),p,len(p),t)
    def test_round_trip(self):
        for capacity in [20,64,180,514]:
            for size in [1,12,172,173,1024]:
                with self.subTest(capacity=capacity,size=size):
                    message=bytes(65+i%26 for i in range(size));f=Frame();offset=0
                    while offset<size:
                        packet=self.packet(message,offset,capacity=capacity)
                        self.assertTrue(self.feed(f,packet,offset))
                        offset+=len(packet)-8
                    self.assertTrue(f.complete);self.assertEqual(f.token,65535)
                    self.assertEqual(f.bytes,message)
                    self.assertFalse(self.feed(f,self.packet(message,0)))
    def test_invalid_sequences_reset_and_fresh_start_recovers(self):
        message=b'a'*100
        first=self.packet(message,0);second=self.packet(message,12)
        for invalid,elapsed in [(second,3001),(self.packet(message,24),1),
                                (self.packet(message,12,token=2),1),
                                (second[:1]+b'\x02'+second[2:],1)]:
            f=Frame();self.assertTrue(self.feed(f,first))
            self.assertFalse(self.feed(f,invalid,elapsed));self.assertFalse(f.active)
            self.assertTrue(self.feed(f,first,elapsed+1))
    def test_oversize_and_nonstart_rejected(self):
        f=Frame();self.assertFalse(self.feed(f,self.packet(b'a'*30,12)))
        for packet in [b'',b'\x01'*8,bytes([1,3,0,0,1,5,0,0])+b'x',bytes([2,3,0,0,1,0,0,0])+b'x']:
            self.assertFalse(self.feed(f,packet))

    def test_stale_owner_tick_cannot_expire_a_newer_fragment(self):
        message=b'a'*30
        f=Frame()
        self.assertTrue(self.feed(f,self.packet(message,0),101))
        # The BLE task received at 101 ms after the owner captured its 100 ms tick.
        self.assertFalse(self.lib.gw_ble_frame_expire(C.byref(f),100))
        self.assertTrue(f.active)
        self.assertEqual(f.used,12)
        self.assertTrue(self.feed(f,self.packet(message,12),102))
        self.assertTrue(self.feed(f,self.packet(message,24),103))
        self.assertTrue(f.complete)
        self.assertEqual(f.bytes,message)
        self.assertFalse(self.lib.gw_ble_frame_expire(C.byref(f),10000))

    def test_only_incomplete_frames_with_elapsed_timeout_expire(self):
        f=Frame(); message=b'a'*30
        self.assertFalse(self.lib.gw_ble_frame_expire(C.byref(f),10000))
        self.assertTrue(self.feed(f,self.packet(message,0),101))
        self.assertFalse(self.lib.gw_ble_frame_expire(C.byref(f),3101))
        self.assertTrue(self.lib.gw_ble_frame_expire(C.byref(f),3102))
        self.assertFalse(f.active)
        self.assertFalse(self.feed(f,self.packet(message,12),3103))
        self.assertTrue(self.feed(f,self.packet(message,0),3104))
