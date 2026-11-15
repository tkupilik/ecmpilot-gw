"""Actual task snapshot/JSON adapter with substituted RTOS and HTTP boundaries."""
import ctypes as c
import json
from pathlib import Path
import unittest


class TaskStatsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.lib = c.CDLL(str(Path(__file__).resolve().parents[1] / 'build-host-tests/udp-test.dll'))
        cls.lib.gw_test_tasks.argtypes = [c.c_int]
        cls.lib.gw_test_tasks.restype = c.c_char_p
        cls.lib.gw_test_tasks_status.restype = c.c_char_p

    def test_snapshot_units_affinity_and_64_bit_counters(self):
        data = json.loads(self.lib.gw_test_tasks(0))
        self.assertEqual((6000000000, 2, 64), (data['sampled_us'], data['cores'], data['capacity']))
        self.assertEqual([0, 1, None], [task['core'] for task in data['tasks']])
        self.assertEqual([0, 1, None], [task['idle_core'] for task in data['tasks']])
        self.assertEqual(['running', 'running', 'blocked'], [task['state'] for task in data['tasks']])
        worker = data['tasks'][2]
        self.assertEqual(('worker', 'blocked', 5000000002, 1536, '0x3fc90100'),
                         (worker['name'], worker['state'], worker['runtime_us'], worker['stack_min_free_bytes'], worker['stack_base']))
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_capacity_failure_releases_lock_and_returns_503(self):
        self.assertIn(b'capacity exceeded', self.lib.gw_test_tasks(1))
        self.assertEqual(b'503 Service Unavailable', self.lib.gw_test_tasks_status())
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_heap_capability_views_and_absent_psram(self):
        data = json.loads(self.lib.gw_test_tasks(0))
        ram, dma, psram = data['heap']
        self.assertEqual('Internal RAM', ram['name'])
        self.assertEqual((300000, 200000, 100000, 90000, 64000, 7), tuple(ram[k] for k in ('total_bytes','allocated_bytes','free_bytes','minimum_free_bytes','largest_free_block_bytes','free_blocks')))
        self.assertEqual(50000, dma['free_bytes'])
        self.assertEqual(0, psram['total_bytes'])
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_full_capacity_uses_bounded_chunks_and_copies_names_before_unlock(self):
        data = json.loads(self.lib.gw_test_tasks(2))
        self.assertEqual(64, len(data['tasks']))
        self.assertEqual('worker', data['tasks'][-1]['name'])
        self.assertGreater(self.lib.gw_test_vars_chunks(), 2)
        self.assertLessEqual(self.lib.gw_test_vars_max_chunk(), 1024)
        self.assertEqual(1, self.lib.gw_test_vars_ended())
        self.assertEqual(0, self.lib.gw_test_tasks_result())
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_maximally_escaped_names_still_fit(self):
        data = json.loads(self.lib.gw_test_tasks(3))
        self.assertEqual(64, len(data['tasks']))
        self.assertEqual('\x01' * 15, data['tasks'][-1]['name'])
        self.assertEqual(1, self.lib.gw_test_vars_ended())
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_integer_counters_do_not_round_through_double(self):
        data = json.loads(self.lib.gw_test_tasks(4))
        self.assertEqual(9007199254740993, data['sampled_us'])
        self.assertEqual(9007199254740995, data['tasks'][2]['runtime_us'])

    def test_failed_send_stops_without_success_terminator(self):
        self.lib.gw_test_tasks(5)
        self.assertNotEqual(0, self.lib.gw_test_tasks_result())
        self.assertEqual(2, self.lib.gw_test_vars_chunks())
        self.assertEqual(0, self.lib.gw_test_vars_ended())
        self.assertEqual(0, self.lib.gw_test_tasks_errors())

    def test_full_response_requires_no_cjson_allocations(self):
        allocations = []
        alloc_type = c.CFUNCTYPE(c.c_void_p, c.c_size_t)
        free_type = c.CFUNCTYPE(None, c.c_void_p)
        class Hooks(c.Structure):
            _fields_ = [('allocate', alloc_type), ('free', free_type)]
        def denied(size):
            allocations.append(size)
            return None
        hooks = Hooks(alloc_type(denied), free_type(lambda _: None))
        self.lib.cJSON_InitHooks.argtypes = [c.c_void_p]
        self.lib.cJSON_InitHooks(c.byref(hooks))
        try:
            self.assertEqual(64, len(json.loads(self.lib.gw_test_tasks(2))['tasks']))
            self.assertEqual([], allocations)
            self.assertEqual(0, self.lib.gw_test_tasks_result())
        finally:
            self.lib.cJSON_InitHooks(None)
