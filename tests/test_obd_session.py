"""Native lease/queue policy: bounded storage, retries, expiry and result retention."""
import ctypes as c
import unittest
from pathlib import Path

class Lease(c.Structure):
    _fields_=[('client',c.c_char*33),('session',c.c_char*33),('sequence',c.c_uint32),('expires',c.c_uint64),('enabled',c.c_bool)]
class Request(c.Structure):
    _fields_=[('id',c.c_uint32),('plan',c.c_uint32),('timeout',c.c_uint32),('tx',c.c_uint16),('rx',c.c_uint16),('payload',c.c_uint8*7),('length',c.c_uint8)]
class Slot(c.Structure):
    _fields_=[('request',Request),('received',c.c_uint64),('state',c.c_uint8),('result',c.c_uint8),('length',c.c_uint8),('response',c.c_uint8*64)]
class Queue(c.Structure):
    _fields_=[('slots',Slot*4),('last',c.c_uint32),('ack',c.c_uint32)]

class ObdSessionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib=c.CDLL(str(Path(__file__).resolve().parents[1]/'build-host-tests/udp-test.dll'))
        cls.lib.gw_obd_session_update.argtypes=[c.POINTER(Lease),c.c_char_p,c.c_char_p,c.c_uint32,c.c_bool,c.c_uint64]
        cls.lib.gw_obd_session_update.restype=c.c_char_p
        cls.lib.gw_obd_session_active.argtypes=[c.POINTER(Lease),c.c_uint64]
        cls.lib.gw_obd_session_active.restype=c.c_bool
        cls.lib.gw_diag_enqueue.argtypes=[c.POINTER(Queue),c.POINTER(Request)]
        cls.lib.gw_diag_next.argtypes=[c.POINTER(Queue)]
        cls.lib.gw_diag_next.restype=c.POINTER(Slot)
        cls.lib.gw_diag_complete.argtypes=[c.POINTER(Queue),c.c_uint32,c.c_uint8,c.c_char_p,c.c_size_t,c.c_uint64]
        cls.lib.gw_diag_complete.restype=c.c_bool
        cls.lib.gw_diag_ack.argtypes=[c.POINTER(Queue),c.c_uint32]
        cls.lib.gw_diag_ack.restype=c.c_bool
        cls.lib.gw_diag_cancel_plan.argtypes=[c.POINTER(Queue),c.c_uint32,c.c_uint8]
    def update(self,s,seq=1,active=True,now=0,client=b'a'*32,session=b'b'*32):
        return self.lib.gw_obd_session_update(c.byref(s),client,session,seq,active,now)
    def test_lease_duplicate_cannot_extend_timeout(self):
        s=Lease();self.assertIsNone(self.update(s))
        self.assertIsNone(self.update(s,now=29000))
        self.assertTrue(self.lib.gw_obd_session_active(c.byref(s),29999))
        self.assertFalse(self.lib.gw_obd_session_active(c.byref(s),30000))
        self.assertIsNone(self.update(s,now=31000))
        self.assertFalse(self.lib.gw_obd_session_active(c.byref(s),31000))
    def test_renew_close_and_delayed_packet(self):
        s=Lease();self.update(s)
        self.assertIsNone(self.update(s,2,now=10000));self.assertEqual(40000,s.expires)
        self.assertIsNone(self.update(s,3,False,11000))
        self.assertEqual(b'stale_session',self.update(s,2,True,12000))
        self.assertEqual(b'id_conflict',self.update(s,3,True,12000))
        self.assertFalse(self.lib.gw_obd_session_active(c.byref(s),12000))
    def test_session_ownership_and_large_uptime(self):
        s=Lease();now=2**32+1000
        self.assertIsNone(self.update(s,now=now))
        self.assertEqual(b'session_busy',self.update(s,now=now+1,client=b'c'*32))
        self.assertIsNone(self.update(s,now=now+30000,client=b'c'*32,session=b'd'*32))
        self.assertEqual(b'session_busy',self.update(s,2,False,now+30001))
    def request(self,id=1,plan=1):
        return Request(id,plan,2000,0x6b4,0x694,(c.c_uint8*7)(0x22,0xd8,0x7d),3)
    def test_queue_bounds_duplicate_and_conflict(self):
        q=Queue()
        for id in range(1,5):self.assertEqual(0,self.lib.gw_diag_enqueue(c.byref(q),c.byref(self.request(id))))
        self.assertEqual(2,self.lib.gw_diag_enqueue(c.byref(q),c.byref(self.request(5))))
        self.assertEqual(1,self.lib.gw_diag_enqueue(c.byref(q),c.byref(self.request(1))))
        self.assertEqual(3,self.lib.gw_diag_enqueue(c.byref(q),c.byref(self.request(1,2))))
        self.assertLessEqual(c.sizeof(q),512)
    def test_result_retained_until_ack_and_never_replayed(self):
        q=Queue();r=self.request();self.lib.gw_diag_enqueue(c.byref(q),c.byref(r))
        self.assertEqual(1,self.lib.gw_diag_next(c.byref(q)).contents.request.id)
        self.assertFalse(bool(self.lib.gw_diag_next(c.byref(q))))
        self.assertFalse(self.lib.gw_diag_ack(c.byref(q),1))
        self.assertTrue(self.lib.gw_diag_complete(c.byref(q),1,2,b'abc',3,1234))
        self.assertEqual(1,self.lib.gw_diag_enqueue(c.byref(q),c.byref(r)))
        self.assertEqual(b'abc',bytes(next(s for s in q.slots if s.state==3).response[:3]))
        self.assertFalse(self.lib.gw_diag_ack(c.byref(q),2))
        self.assertTrue(self.lib.gw_diag_ack(c.byref(q),1))
        self.assertTrue(self.lib.gw_diag_ack(c.byref(q),1))
        self.assertEqual(4,self.lib.gw_diag_enqueue(c.byref(q),c.byref(r)))
    def test_overflow_does_not_truncate_and_plan_cancel_keeps_inflight(self):
        q=Queue()
        for id in range(1,4):self.lib.gw_diag_enqueue(c.byref(q),c.byref(self.request(id)))
        self.lib.gw_diag_next(c.byref(q))
        self.lib.gw_diag_cancel_plan(c.byref(q),1,99)
        self.assertEqual(1,sum(s.state==2 for s in q.slots));self.assertEqual(2,sum(s.state==3 for s in q.slots))
        self.assertFalse(self.lib.gw_diag_complete(c.byref(q),1,2,b'x'*65,65,0))
        self.assertTrue(self.lib.gw_diag_complete(c.byref(q),1,10,None,0,10))
        self.assertTrue(self.lib.gw_diag_ack(c.byref(q),3))
        self.assertTrue(all(s.state==0 for s in q.slots))

class ObdSessionWireTests(unittest.TestCase):
    def setUp(self):
        from test_udp import Codec
        self.codec=Codec(); self.lib=self.codec.lib
        self.lib.gw_test_nvs_reset();self.assertEqual(0,self.lib.gw_elm_init())
        self.lib.gw_elm_live_active.argtypes=[c.c_uint64];self.lib.gw_elm_live_active.restype=c.c_bool
        self.lib.gw_elm_live_poll.argtypes=[c.c_uint64]
        reply=self.codec.call(self.codec.request('elm327.set',dict(rev=1,address='00:10:CC:4F:36:03',address_type='public')))
        self.assertNotIn('error',reply)
    def presence(self,seq=1,active=True,**overrides):
        r=self.codec.request('obd.session',dict(session='b'*32,sequence=seq,active=active));r.update(overrides)
        return self.codec.call(r)
    def test_presence_retries_are_passive_and_do_not_wake_vehicle(self):
        before=self.codec.read('request.vehicle.generation')
        self.assertTrue(self.presence()['obd_session']);self.assertTrue(self.presence()['obd_session'])
        self.assertTrue(self.lib.gw_elm_live_active(self.codec.now))
        self.assertEqual(before,self.codec.read('request.vehicle.generation'))
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(5,self.codec.read('request.elm.operation'))
        self.assertEqual(1,self.codec.read('request.elm.generation'))
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(1,self.codec.read('request.elm.generation'))
    def test_wrong_boot_owner_and_stale_renew_are_rejected(self):
        self.assertEqual('wrong_boot',self.presence(boot='f'*32)['error'])
        self.assertTrue(self.presence()['obd_session'])
        self.assertEqual('session_busy',self.presence(client='c'*32)['error'])
        self.assertTrue(self.presence(2,False)['obd_session'])
        self.assertEqual('stale_session',self.presence()['error'])
        self.assertFalse(self.lib.gw_elm_live_active(self.codec.now))
    def test_lease_expires_at_30_seconds_and_force_cannot_restart_it(self):
        self.presence();self.codec.advance(30000)
        self.codec.set('elm.live.requested',1)
        self.assertFalse(self.lib.gw_elm_live_active(self.codec.now))
        self.assertTrue(self.presence(2)['obd_session'])
        self.assertTrue(self.lib.gw_elm_live_active(self.codec.now))

    def test_ota_pauses_live_lease_and_refresh_then_resumes_after_failed_upload(self):
        self.presence()
        self.codec.set('system.ota_active', 1, force=False)
        self.assertFalse(self.lib.gw_elm_live_active(self.codec.now))
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(0, self.codec.read('request.elm.generation'))
        self.assertNotEqual(0, self.lib.gw_elm_request(1))
        self.codec.set('elm.snapshot.requested', 1, force=False)
        self.lib.gw_elm_refresh_poll()
        self.assertEqual(0, self.codec.read('request.elm.generation'))
        self.assertEqual(0, self.codec.read('elm.snapshot.consumed'))
        self.codec.set('system.ota_active', 0, force=False)
        self.assertTrue(self.lib.gw_elm_live_active(self.codec.now))
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(5, self.codec.read('request.elm.operation'))
        self.assertEqual(1, self.codec.read('request.elm.generation'))

    def test_ota_can_pause_a_live_operation_already_admitted(self):
        self.presence()
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(1, self.codec.read('request.elm.generation'))
        self.codec.set('elm.stack_active', 1, force=False)
        self.codec.set('system.ota_active', 1, force=False)
        self.assertFalse(self.lib.gw_elm_live_active(self.codec.now))
        self.lib.gw_elm_live_poll(self.codec.now)
        self.assertEqual(1, self.codec.read('request.elm.generation'))
