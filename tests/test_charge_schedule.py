"""Off-peak policy, real CAN controller/mailboxes and NVS; never opens CAN."""
import ctypes as ct
import datetime as dt
import unittest
import test_vehicle_control as vc
from test_udp import Codec


class ChargeScheduleTests(unittest.TestCase):
    def setUp(self):
        Codec('udp-info-test.dll').lib.gw_test_nvs_reset()
        self.h=vc.VehicleControlTests('runTest'); self.h.setUp()
        self.g,self.lib=self.h.g,self.h.lib
        self.lib.gw_vehicle_clock_receive.argtypes=[ct.c_uint]*5
        self.lib.gw_vehicle_clock_receive.restype=ct.c_bool
        self.lib.gw_charge_schedule_blocks_sleep.restype=ct.c_bool
        self.native='B9 C2'  # preserve reserved bits and 07:30
        self.g.set('charge.state',2,force=False)
        self.g.set('bsi.charging_hmi_state',1,force=False)
        self.h.frame(0x160,self.native)

    def tearDown(self):
        self.lib.gw_test_nvs_reset()
        self.lib.gw_charge_schedule_init()

    def clock(self,hour=7,minute=0,day=11,month=11,year=2026):
        return self.lib.gw_vehicle_clock_receive(year,month,day,hour,minute)

    def status(self):
        return self.g.call(self.g.request('charge.schedule.get',{}))['charge_schedule']

    def save(self,enabled=True,slots=None,rev=None):
        args={'rev':self.status()['rev'] if rev is None else rev,'enabled':enabled,
              'blocked_intervals':slots if slots is not None else [self.slot()]}
        return self.g.call(self.g.request('charge.schedule.set',args))

    @staticmethod
    def slot(start='07:00',end='09:00',days=127,enabled=True):
        return {'enabled':enabled,'days':days,'from':start,'to':end}

    def reply(self,frame):
        if frame[1]==0x394:self.h.frame(0x160,self.native)
        elif frame[1]==0x35B:
            self.native=frame[2].hex();self.h.frame(0x160,frame[2])

    def pump(self,ms=3000):self.h.pump(ms,reply=self.reply)

    def test_start_requires_real_connected_sample_and_keeps_native_time(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.assertEqual('blocked',self.status()['state'])
        self.assertEqual(bytes.fromhex('F9 C2'),self.h.sent(0x35B)[0][2])
        self.assertTrue(self.status()['active'])
        self.assertTrue(self.lib.gw_charge_schedule_blocks_sleep())
        self.pump();self.assertEqual(1,len(self.h.sent(0x35B)))

    def test_end_resumes_without_cable_soc_or_ready_gate(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.g.set('charge.connected',0,force=False);self.g.set('battery.soc_pct_x10',1000,force=False)
        self.clock(9);self.pump()
        self.assertEqual(bytes.fromhex('B9 C2'),self.h.sent(0x35B)[-1][2])
        self.assertFalse(self.status()['active']);self.assertFalse(self.lib.gw_charge_schedule_blocks_sleep())

    def test_unknown_or_disconnected_and_forced_connection_skip_both_edges(self):
        for mode in ['unknown','disconnected','force']:
            self.setUp();self.clock()
            if mode=='disconnected':self.g.set('charge.connected',0,force=False)
            elif mode=='force':self.g.set('charge.connected',1)
            self.save();self.pump();self.assertEqual([],self.h.frames)
            self.g.set('charge.connected',1,force=False);self.pump();self.assertEqual([],self.h.frames)
            self.clock(9);self.pump();self.assertEqual([],self.h.frames)

    def test_disable_unwinds_own_pause_even_without_clock(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.clock(31);self.save(enabled=False);self.pump()
        self.assertEqual(bytes.fromhex('B9 C2'),self.h.sent(0x35B)[-1][2])
        self.assertFalse(self.status()['active'])

    def test_overlap_and_touching_intervals_resume_only_at_union_end(self):
        self.clock();self.g.set('charge.connected',1,force=False)
        self.save(slots=[self.slot('07:00','09:00'),self.slot('08:00','10:00'),self.slot('10:00','11:00')]);self.pump()
        self.assertEqual('2026-11-11T11:00',self.status()['next_local'])
        self.clock(9);self.pump();self.assertEqual(1,len(self.h.sent(0x35B)))
        self.clock(11);self.pump();self.assertEqual(2,len(self.h.sent(0x35B)))

    def test_weekday_and_overnight_use_vehicle_calendar_without_dst(self):
        self.clock(23,30);self.g.set('charge.connected',1,force=False)
        self.save(slots=[self.slot('23:00','01:00',16)]);self.pump()
        self.assertEqual('2026-11-12T01:00',self.status()['next_local'])
        self.clock(0,30,day=12);self.pump();self.assertEqual(1,len(self.h.sent(0x35B)))
        self.clock(1,0,day=12);self.pump();self.assertEqual(2,len(self.h.sent(0x35B)))

    def test_restart_preserves_obligation_and_waits_for_vehicle_clock(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.h.setUp();self.g,self.lib=self.h.g,self.h.lib
        self.pump();self.assertEqual([],self.h.frames);self.assertEqual('waiting_clock',self.status()['state'])
        self.clock(9);self.pump()
        self.assertEqual(bytes.fromhex('B9 C2'),self.h.sent(0x35B)[-1][2]);self.assertFalse(self.status()['active'])

    def test_configuration_cas_validation_persistence_and_maximum_packet(self):
        old=self.status();self.assertFalse(old['enabled'])
        self.save();rev=self.status()['rev'];self.assertGreater(rev,old['rev'])
        self.assertIn('charge_schedule',self.save(rev=old['rev']))  # same desired retry
        self.assertEqual('settings_conflict',self.save(enabled=False,rev=old['rev'])['error'])
        for slots in [[self.slot(end='07:00')],[self.slot(days=0)],[self.slot(start='24:00')],[self.slot()]*9,[]]:
            self.assertEqual('invalid_argument',self.save(slots=slots)['error'])
        self.save(slots=[self.slot()]*8);self.clock();self.pump(1000)
        self.assertEqual(8,len(self.status()['blocked_intervals']))
        self.lib.gw_charge_schedule_init();self.assertTrue(self.status()['enabled'])
        self.lib.gw_test_nvs_fail_commit(1)
        self.assertEqual('storage_error',self.save(enabled=False)['error']);self.assertTrue(self.status()['enabled'])
        self.lib.gw_test_nvs_fail_commit(0)

    def test_missing_clock_never_wakes_and_invalid_calendar_is_rejected(self):
        self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.assertEqual('waiting_clock',self.status()['state']);self.assertEqual([],self.h.frames)
        self.assertFalse(self.clock(day=29,month=2,year=2026));self.assertIsNone(self.status()['clock']['local'])
        self.assertTrue(self.clock(day=29,month=2,year=2028))

    def test_capture_clock_and_free_running_clock_keep_source_age(self):
        self.h.frame(0x276,'9A 6B 86 17 01 3F FE 84')
        self.assertEqual('2026-11-06T23:01',self.status()['clock']['local'])
        self.g.advance(1000);self.h.frame(0x276,'9A 6B 86 17 01 3F FE 84')
        self.g.advance(60000)
        clock=self.status()['clock'];self.assertEqual('2026-11-06T23:02',clock['local'])
        self.assertGreaterEqual(clock['age_ms'],60000)

    def test_storage_failure_cannot_start_pause(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        self.lib.gw_test_nvs_fail_commit(1);self.pump()
        self.assertEqual([],self.h.sent(0x35B));self.assertEqual('storage_error',self.status()['state'])
        self.lib.gw_test_nvs_fail_commit(0)

    def test_lost_pause_ack_still_undoes_a_submitted_mode_at_end(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        self.h.pump(6000,reply=lambda f:self.h.frame(0x160,self.native) if f[1]==0x394 else None)
        self.assertEqual(3,len(self.h.sent(0x35B)));self.assertFalse(self.status()['active'])
        self.assertTrue(self.lib.gw_charge_schedule_blocks_sleep())
        self.native='F9 C2'  # vehicle accepted the pause; its acknowledgement was lost
        self.clock(9);self.pump()
        self.assertEqual(bytes.fromhex('B9 C2'),self.h.sent(0x35B)[-1][2])
        self.assertEqual(0,self.g.read('charge_plan.pending'))

    def test_failed_wake_without_mode_submission_does_not_create_resume(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        self.h.pump(3000,bsi=None)
        self.assertEqual([],self.h.sent(0x35B));self.assertEqual(10,len(self.h.sent(0x43C)))
        self.clock(9);self.pump();self.assertEqual([],self.h.sent(0x35B))

    def test_restart_between_submission_and_ack_preserves_resume_intent(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        self.h.pump(1000,reply=lambda f:self.h.frame(0x160,self.native) if f[1]==0x394 else None)
        self.assertEqual(1,len(self.h.sent(0x35B)))
        self.h.setUp();self.g,self.lib=self.h.g,self.h.lib
        self.native='F9 C2'  # retained vehicle mode after gateway restart
        self.clock(9);self.pump();self.assertEqual(bytes.fromhex('B9 C2'),self.h.sent(0x35B)[-1][2])

    def test_failed_journal_clear_retries_storage_without_replaying_can(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.clock(9)
        def reply(frame):
            if frame[1]==0x35B:self.lib.gw_test_nvs_fail_commit(1)
            self.reply(frame)
        self.h.pump(3000,reply=reply)
        count=len(self.h.sent(0x35B));self.assertEqual(2,count)
        self.assertEqual('storage_error',self.status()['state'])
        self.lib.gw_test_nvs_fail_commit(0);self.g.advance(60000);self.pump()
        self.assertEqual(count,len(self.h.sent(0x35B)));self.assertFalse(self.status()['active'])

    def test_maximum_correlated_reply_fits_with_long_revision_and_clock_age(self):
        self.clock();self.save(slots=[self.slot(enabled=False)]*8,enabled=False)
        self.g.set('charge_plan.revision',2147483647,force=False)
        self.g.advance(86400000);self.lib.gw_charge_schedule_tick()
        request=self.g.request('charge.schedule.get',{})
        request.update(correlation_id=4294967295,client_session='f'*32)
        self.assertEqual(8,len(self.g.call(request)['charge_schedule']['blocked_intervals']))

    def test_mode_sequence_restarts_refresh_interval_to_avoid_duplicate_wake(self):
        self.clock(6,59);self.g.set('charge.connected',1,force=False);self.save()
        auto=self.g.call(self.g.request('auto_refresh.get',{}))['auto_refresh']
        args={'rev':auto['rev'],'enabled':True,'standby_min':1,'charging_min':1,'min_aux_soc_pct':50}
        self.g.call(self.g.request('auto_refresh.set',args));self.lib.gw_vehicle_control_tick()
        self.g.advance(59000);self.clock(7)
        self.g.set('charge.state',2,force=False);self.g.set('bsi.charging_hmi_state',1,force=False);self.h.frame(0x160,self.native)
        self.pump()
        self.assertEqual(1,len(self.h.sent(0x394)))
        current=self.g.call(self.g.request('auto_refresh.get',{}))['auto_refresh']
        self.assertGreater(current['remaining_ms'],57000)

    def test_manual_delayed_0500_is_never_owned_or_resumed_at_2000(self):
        self.clock(15,45,day=28);self.g.set('charge.connected',1,force=False)
        self.native='C1 2C';self.h.frame(0x160,self.native)
        self.g.set('charge.state',1,force=False)
        self.save(slots=[self.slot('06:00','20:00')]);self.pump()
        self.assertEqual('skipped',self.status()['state'])
        self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.clock(20,0,day=28);self.pump()
        self.assertEqual([],self.h.frames)

    def test_delayed_mode_wins_even_if_charging_status_still_says_charging(self):
        self.clock();self.g.set('charge.connected',1,force=False)
        self.native='F9 C2';self.h.frame(0x160,self.native)
        self.save();self.pump();self.clock(9);self.pump()
        self.assertEqual([],self.h.frames)

    def test_disabled_evening_period_has_no_edges(self):
        self.clock(15,45,day=28);self.g.set('charge.connected',1,force=False)
        self.save(slots=[self.slot('00:00','02:00'),self.slot('06:00','20:00',enabled=False)])
        self.pump();self.clock(20,0,day=28);self.pump()
        self.assertEqual([],self.h.frames)

    def test_stale_waiting_fault_complete_and_forced_charging_cannot_pause(self):
        for state in (0,1,3,4):
            self.setUp();self.clock();self.g.set('charge.connected',1,force=False)
            self.g.set('charge.state',state,force=False);self.save();self.pump()
            self.assertEqual([],self.h.frames)
        self.setUp();self.clock();self.g.set('charge.connected',1,force=False)
        self.g.advance(6000);self.save();self.pump();self.assertEqual([],self.h.frames)
        self.setUp();self.clock();self.g.set('charge.connected',1,force=False)
        self.g.set('charge.state',1,force=False);self.g.set('charge.state',2)
        self.save();self.pump();self.assertEqual([],self.h.frames)

    def test_refresh_reveals_manual_delay_before_first_tx(self):
        self.clock();self.g.set('charge.connected',1,force=False)
        self.save();self.native='F9 C2';self.pump()
        self.assertEqual([],self.h.sent(0x35B));self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.clock(9);self.pump();self.assertEqual([],self.h.sent(0x35B))

    def test_manual_same_mode_request_releases_ownership(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.assertTrue(self.status()['active'])
        self.h.start(self.h.action('charge.mode.set',{'mode':'deferred','start_local':'07:30','timezone':'Europe/Prague'}))
        self.pump();self.assertEqual(0,self.g.read('charge_plan.pending'))
        count=len(self.h.sent(0x35B));self.clock(9);self.pump()
        self.assertEqual(count,len(self.h.sent(0x35B)))

    def test_external_time_change_releases_ownership_and_survives_restart(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.native='C1 2C';self.h.frame(0x160,self.native);self.pump(1000)
        self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.h.setUp();self.g,self.lib=self.h.g,self.h.lib
        self.clock(9);self.pump();self.assertEqual([],self.h.frames)

    def test_resume_refresh_cannot_overwrite_changed_native_time(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        count=len(self.h.sent(0x35B));self.native='C1 2C'
        self.clock(9);self.pump()
        self.assertEqual(count,len(self.h.sent(0x35B)))
        self.assertEqual(0,self.g.read('charge_plan.pending'))

    def test_unacknowledged_pause_not_applied_does_not_send_resume(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        self.h.pump(6000,reply=lambda f:self.h.frame(0x160,self.native) if f[1]==0x394 else None)
        count=len(self.h.sent(0x35B));self.clock(9);self.pump()
        self.assertEqual(count,len(self.h.sent(0x35B)))
        self.assertEqual(0,self.g.read('charge_plan.pending'))

    def test_manual_override_storage_retry_cannot_restore_pause(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save();self.pump()
        self.lib.gw_test_nvs_fail_commit(1)
        self.h.start(self.h.action('charge.mode.set',{'mode':'deferred','start_local':'05:00','timezone':'Europe/Prague'}))
        self.pump();count=len(self.h.sent(0x35B));self.clock(9);self.pump()
        self.assertEqual(count,len(self.h.sent(0x35B)))
        self.lib.gw_test_nvs_fail_commit(0);self.g.advance(60000);self.pump()
        self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.assertEqual(count,len(self.h.sent(0x35B)))

    def test_upgrade_discards_legacy_ownership_but_preserves_periods(self):
        self.save(slots=[self.slot('06:00','20:00')]);revision=self.status()['rev']
        self.lib.gw_test_nvs_charge_pause_v1()
        self.h.setUp();self.g,self.lib=self.h.g,self.h.lib
        self.assertEqual(revision,self.status()['rev'])
        self.assertEqual('06:00',self.status()['blocked_intervals'][0]['from'])
        self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.clock(20);self.pump();self.assertEqual([],self.h.frames)

    def test_charge_stops_after_refresh_before_mode_submission(self):
        self.clock();self.g.set('charge.connected',1,force=False);self.save()
        for _ in range(100):
            self.h.step(serve=False)
            if self.g.read('control.tx.id')==0x35B and self.g.read('control.tx.pending')==1:
                break
            f=self.h.drain()
            if f:self.reply(f)
        else:self.fail('Mode frame was not prepared')
        self.g.set('charge.state',1,force=False)
        self.assertIsNone(self.h.drain())
        self.pump();self.assertEqual([],self.h.sent(0x35B))
        self.assertEqual(0,self.g.read('charge_plan.pending'))
        self.clock(9);self.pump();self.assertEqual([],self.h.sent(0x35B))
