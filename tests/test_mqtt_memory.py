"""Bounded HA serializers and the real fixed ESP-MQTT outbox implementation."""
import ctypes as c
import json
import re
import unittest
from ha_json import HaJson
from test_udp import Codec, ROOT


class FixedJsonTests(unittest.TestCase):
    def setUp(self):
        self.g = Codec('udp-info-test.dll')
        self.lib = self.g.lib
        self.ha = HaJson(self.lib)
        self.lib.gw_ha_entity_count.restype = c.c_size_t
        self.lib.gw_mqtt_publication_fits.argtypes=[c.c_size_t,c.c_size_t,c.c_int]
        self.lib.gw_mqtt_publication_fits.restype=c.c_bool

    def test_all_maximum_fields_fit_state_cache_and_maximum_ages_fit_work_buffer(self):
        enum = (ROOT/'main/process_data.h').read_text().split('typedef enum {',1)[1].split('} gw_variable_id_t',1)[0]
        ids = {name:i for i,name in enumerate(re.findall(r'\bGW_VAR_[A-Z0-9_]+\b',enum))}
        source = (ROOT/'main/ha_telemetry.c').read_text(encoding='utf-8').split('// Retained discovery',1)[0]
        pattern = r'\{(GW_VAR_\w+),"[^"]+","[^"]+",(?:"[^"]*"|NULL),(?:"[^"]*"|NULL),\d+,(-?[\dxA-Fa-f]+),(-?[\dxA-Fa-f]+),(\w+),'
        fields = re.findall(pattern,source)
        self.assertGreater(len(fields),40)
        for name,lo,hi,kind in fields:
            value = 0xFF0000|1439 if kind=='PROGRAM' else int(hi,0)
            self.lib.varstore_write(ids[name],value)
        state = self.ha.state(capacity=2048)
        self.assertIsNotNone(state)
        self.assertLess(len(state),2048)
        self.assertTrue(self.lib.gw_mqtt_publication_fits(160,len(state),0))
        self.assertIn('Sun',json.loads(state)['preconditioning_program1'])
        self.g.advance(0xFFFFFF00)
        diagnostics=self.ha.diagnostics()
        self.assertGreater(json.loads(diagnostics)['age_s']['soc_pct'],4000000)
        self.assertLess(len(diagnostics),3072)
        self.assertTrue(self.lib.gw_mqtt_publication_fits(176,len(diagnostics),0))

    def test_short_buffers_are_cleared_without_writing_canaries(self):
        for name in ('state','diagnostics','unavailable'):
            function=getattr(self.lib,'gw_ha_'+name+'_json')
            for capacity in (0,1,8,64):
                buffer=c.create_string_buffer(b'X'*80,81)
                self.assertEqual(0,function(buffer,capacity))
                self.assertEqual(b'X'*(81-capacity-1)+b'\0',buffer.raw[capacity:])
                if capacity:self.assertEqual(0,buffer.raw[0])

    def test_discovery_escaping_and_all_entities_fit_outbox_packet_slot(self):
        node=b'n'*39;state=b's'*153+b'/state';status=b't'*159
        for i in range(self.lib.gw_ha_entity_count()):
            data=self.ha.discovery(i,node,state,status,b'v'*31,b'a'*12,0xFFFFFFFF)
            self.assertIsNotNone(data,i)
            self.assertLess(len(data)+192+8,3072)
            self.assertTrue(self.lib.gw_mqtt_publication_fits(192,len(data),1))
            self.assertEqual(node.decode(),json.loads(data)['device']['identifiers'][0])
        strange=b'quote" slash\\ newline\n\x01'
        data=self.ha.discovery(0,b'node',b'gw/state',b'gw/status',strange,b'123',30)
        self.assertEqual(strange.decode(),json.loads(data)['device']['sw_version'])
        self.assertIsNone(self.ha.discovery(0,node,state,status,b'v'*31,b'a'*12,30,capacity=32))

    def test_serializers_do_not_use_cjson_allocator(self):
        malloc_type=c.CFUNCTYPE(c.c_void_p,c.c_size_t)
        free_type=c.CFUNCTYPE(None,c.c_void_p)
        calls=[]
        @malloc_type
        def fail(size):calls.append(size);return None
        @free_type
        def release(pointer):self.fail('Unexpected free from HA serializer')
        class Hooks(c.Structure):_fields_=[('malloc',malloc_type),('free',free_type)]
        hooks=Hooks(fail,release)
        self.lib.cJSON_InitHooks.argtypes=[c.c_void_p]
        self.lib.cJSON_InitHooks(c.byref(hooks))
        try:
            self.assertIsNotNone(self.ha.state())
            self.assertIsNotNone(self.ha.diagnostics())
            self.assertIsNotNone(self.ha.unavailable())
            for i in range(self.lib.gw_ha_entity_count()):
                self.assertIsNotNone(self.ha.discovery(i,b'n',b'gw/state',b'gw/status',b'v',b'123',30))
            self.assertEqual([],calls)
        finally:self.lib.cJSON_InitHooks(None)


class Message(c.Structure):
    _fields_=[('data',c.c_void_p),('length',c.c_int),('id',c.c_int),('qos',c.c_int),
              ('type',c.c_int),('remaining',c.c_void_p),('remaining_length',c.c_int)]


class FixedOutboxTests(unittest.TestCase):
    def setUp(self):
        self.lib=c.CDLL(str(ROOT/'build-host-tests/udp-test.dll'))
        lib=self.lib
        lib.outbox_init.restype=c.c_void_p
        lib.outbox_enqueue.argtypes=[c.c_void_p,c.POINTER(Message),c.c_int64];lib.outbox_enqueue.restype=c.c_void_p
        lib.outbox_get.argtypes=[c.c_void_p,c.c_int];lib.outbox_get.restype=c.c_void_p
        lib.outbox_dequeue.argtypes=[c.c_void_p,c.c_int,c.POINTER(c.c_int64)];lib.outbox_dequeue.restype=c.c_void_p
        lib.outbox_get_size.argtypes=[c.c_void_p];lib.outbox_get_size.restype=c.c_uint64
        lib.outbox_item_get_data.argtypes=[c.c_void_p,c.POINTER(c.c_size_t),c.POINTER(c.c_uint16),c.POINTER(c.c_int),c.POINTER(c.c_int)];lib.outbox_item_get_data.restype=c.c_void_p
        lib.outbox_item_get_pending.argtypes=[c.c_void_p]
        lib.outbox_delete_item.argtypes=[c.c_void_p,c.c_void_p]
        lib.outbox_delete.argtypes=[c.c_void_p,c.c_int,c.c_int]
        lib.outbox_set_pending.argtypes=[c.c_void_p,c.c_int,c.c_int]
        lib.outbox_set_tick.argtypes=[c.c_void_p,c.c_int,c.c_int64]
        for name in ('single_expired','expired'):
            getattr(lib,'outbox_delete_'+name).argtypes=[c.c_void_p,c.c_int64,c.c_int64]
        lib.outbox_destroy.argtypes=[c.c_void_p]
        lib.outbox_delete_all_items.argtypes=[c.c_void_p]
        self.box=lib.outbox_init();self.assertTrue(self.box)

    def tearDown(self):self.lib.outbox_destroy(self.box)

    def enqueue(self,data=b'packet',id=1,qos=1,type=3,tick=0,remaining=b''):
        first=c.create_string_buffer(data);rest=c.create_string_buffer(remaining)
        message=Message(c.addressof(first),len(data),id,qos,type,c.addressof(rest),len(remaining))
        return self.lib.outbox_enqueue(self.box,c.byref(message),tick)

    def data(self,item):
        length=c.c_size_t();id=c.c_uint16();type=c.c_int();qos=c.c_int()
        pointer=self.lib.outbox_item_get_data(item,c.byref(length),c.byref(id),c.byref(type),c.byref(qos))
        return c.string_at(pointer,length.value),id.value,type.value,qos.value

    def test_fragmented_message_is_copied_and_pending_packet_retains_stable_storage(self):
        item=self.enqueue(b'A'*1024,remaining=b'B'*900,id=55,tick=10)
        self.assertEqual((b'A'*1024+b'B'*900,55,3,1),self.data(item))
        self.assertEqual(0,self.lib.outbox_set_pending(self.box,55,1))
        for i in range(8):self.assertTrue(self.enqueue(b'C'*200,id=i+100))
        self.assertEqual(item,self.lib.outbox_get(self.box,55))
        self.assertEqual(1,self.lib.outbox_item_get_pending(item))
        self.assertEqual(b'A'*1024+b'B'*900,self.data(item)[0])

    def test_full_fixed_slots_never_evict_and_control_packets_cannot_consume_json_slots(self):
        for i in range(8):self.assertTrue(self.enqueue(b'A'*256,id=i+1))
        self.assertFalse(self.enqueue(b'A',id=99))
        large=[self.enqueue(b'B'*3072,id=20+i) for i in range(2)]
        self.assertTrue(all(large))
        self.assertFalse(self.enqueue(b'B'*300,id=88))
        self.assertEqual(8192,self.lib.outbox_get_size(self.box))
        self.assertEqual(2,self.lib.gw_mqtt_outbox_full_count())
        for i in range(8):self.assertTrue(self.lib.outbox_get(self.box,i+1))
        self.assertFalse(self.enqueue(b'X'*3073,id=89))
        self.assertEqual(8192,self.lib.outbox_get_size(self.box))

    def test_fifo_pending_ack_delete_and_slot_reuse(self):
        first=self.enqueue(id=1);second=self.enqueue(id=2);third=self.enqueue(id=3)
        tick=c.c_int64()
        self.assertEqual(first,self.lib.outbox_dequeue(self.box,0,c.byref(tick)))
        self.lib.outbox_set_pending(self.box,1,1)
        self.assertEqual(second,self.lib.outbox_dequeue(self.box,0,c.byref(tick)))
        self.assertNotEqual(0,self.lib.outbox_delete(self.box,1,8))
        self.assertEqual(0,self.lib.outbox_delete(self.box,1,3))
        reused=self.enqueue(id=4)
        self.assertTrue(reused)
        self.assertEqual(second,self.lib.outbox_dequeue(self.box,0,c.byref(tick)))
        self.lib.outbox_delete_item(self.box,second);self.lib.outbox_delete_item(self.box,third)
        self.assertEqual(reused,self.lib.outbox_dequeue(self.box,0,c.byref(tick)))

    def test_expiration_tick_update_and_destroy_reinitialization(self):
        self.enqueue(id=1,tick=10);self.enqueue(id=2,tick=20)
        self.lib.outbox_set_tick(self.box,2,100)
        self.assertEqual(-1,self.lib.outbox_delete_single_expired(self.box,20,10))
        self.assertEqual(1,self.lib.outbox_delete_single_expired(self.box,21,10))
        self.assertEqual(0,self.lib.outbox_delete_expired(self.box,80,10))
        self.assertEqual(1,self.lib.outbox_delete_expired(self.box,111,10))
        self.assertEqual(0,self.lib.outbox_get_size(self.box))
        self.assertFalse(self.lib.outbox_init())  # fail closed for a second client
        self.lib.outbox_destroy(self.box);self.box=self.lib.outbox_init()
        self.assertTrue(self.box)
        for i in range(1000):
            item=self.enqueue(b'Z'*3000,id=5)
            self.assertTrue(item)
            self.assertEqual(0,self.lib.outbox_delete_item(self.box,item))
        self.assertEqual(0,self.lib.outbox_get_size(self.box))
