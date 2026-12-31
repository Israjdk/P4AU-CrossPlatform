#!/usr/bin/env python3
"""Tests for the P4AU private/dedicated online server (store + RMC handlers).

Run from the repository root with the project venv:
    private/venv/bin/python -m unittest tests/test_p4au_online.py -v
"""
from __future__ import annotations

import hashlib
import json
import os
import struct
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
if str(TOOLS) not in sys.path:
    sys.path.insert(0, str(TOOLS))

import p4au_store  # noqa: E402
import online_server as srv  # noqa: E402


class DummyConn:
    def __init__(self):
        self.data = []

    def sendall(self, data):
        self.data.append(bytes(data))

    def close(self):
        pass

    def shutdown(self, *args):
        pass


class StoreTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="p4au_store_test_")
        self.store = p4au_store.Store(Path(self.tmp.name) / "test.db")

    def tearDown(self):
        self.store.close()
        self.tmp.cleanup()

    def test_accounts_auth_ban(self):
        acct = self.store.create_account("alice", "secret1", "Alicia")
        self.assertGreater(acct["pid"], 0)
        self.assertGreaterEqual(acct["pid"], 0x4000000000000000)
        self.assertLess(acct["pid"], 0x8000000000000000)
        self.assertNotEqual(acct["pid"], 0x1234ABCD5678EF90)
        other = self.store.create_account("bob", "secret1", "Bob")
        self.assertNotEqual(other["pid"], acct["pid"])
        self.assertEqual(acct["nickname"], "Alicia")
        self.assertIsNone(self.store.authenticate_account("alice", "wrong"))
        self.assertIsNotNone(self.store.authenticate_account("alice", "secret1"))
        with self.assertRaises(p4au_store.StoreError):
            self.store.create_account("alice", "other1")
        with self.assertRaises(p4au_store.StoreError):
            self.store.create_account("x", "1234")
        token = self.store.create_session(acct["pid"])
        self.assertEqual(self.store.verify_session(token)["pid"], acct["pid"])
        self.store.revoke_session(token)
        self.assertIsNone(self.store.verify_session(token))
        self.assertTrue(self.store.set_account_password(acct["pid"], "newpass"))
        self.assertIsNotNone(self.store.authenticate_account("alice", "newpass"))
        self.store.add_ban(acct["pid"], "test ban", time.time() + 60, "tester")
        self.assertTrue(self.store.is_banned(acct["pid"]))
        self.assertFalse(self.store.is_banned(12345))
        self.store.remove_ban(acct["pid"])
        self.assertFalse(self.store.is_banned(acct["pid"]))

    def test_account_friends(self):
        a = self.store.create_account("frienda", "secret1")
        b = self.store.create_account("friendb", "secret2")
        pa, pb = a["pid"], b["pid"]
        self.assertEqual(self.store.add_friend_request(pa, pb), "pending")
        inc, out = self.store.list_friend_requests(pb)
        self.assertEqual([x["pid"] for x in inc], [pa])
        self.assertEqual(self.store.list_friends(pa), [])
        self.store.accept_friend_request(pb, pa)
        self.assertEqual([x["pid"] for x in self.store.list_friends(pa)], [pb])
        self.assertEqual([x["pid"] for x in self.store.list_friends(pb)], [pa])
        self.assertEqual(self.store.friend_pids(pa), [pb])
        self.assertIn(pb, self.store.friend_pids(pa))
        self.store.remove_friend(pa, pb)
        self.assertEqual(self.store.friend_pids(pa), [])
        with self.assertRaises(p4au_store.StoreError):
            self.store.add_friend_request(pa, pa)

    def test_account_cloud_save(self):
        acct = self.store.create_account("saver", "secret1")
        pid = acct["pid"]
        self.assertIsNone(self.store.get_account_save_meta(pid))
        blob = b"PK\x03\x04cloud-save-test"
        meta = self.store.put_account_save(pid, blob)
        self.assertEqual(meta["size"], len(blob))
        self.assertEqual(meta["sha256"], hashlib.sha256(blob).hexdigest())
        got = self.store.get_account_save_data(pid)
        self.assertEqual(got[0], blob)
        self.assertEqual(got[1]["sha256"], meta["sha256"])
        self.assertTrue(self.store.delete_account_save(pid))
        self.assertIsNone(self.store.get_account_save_meta(pid))

    def test_datastore_roundtrip(self):
        self.store.save_datastore_object(1, {"name": "dcode", "owner": 10}, b"hello")
        rows = self.store.load_datastore()
        self.assertEqual(rows[1][0]["name"], "dcode")
        self.assertEqual(rows[1][1], b"hello")
        self.assertEqual(self.store.datastore_stats()["objects"], 1)
        self.assertTrue(self.store.delete_datastore_object(1))
        self.assertEqual(self.store.load_datastore(), {})

    def test_datastore_atomic_replace(self):
        self.store.save_datastore_object(1, {"name": "dcode", "owner": 10}, b"old")
        self.store.save_datastore_object(2, {"name": "dcode", "owner": 10}, b"new", delete_ids=[1])
        rows = self.store.load_datastore()
        self.assertNotIn(1, rows)
        self.assertEqual(rows[2][1], b"new")

    def test_ranking(self):
        a = self.store.create_account("ranka", "secret1")
        b = self.store.create_account("rankb", "secret1")
        self.store.ranking_set_common(a["pid"], 7, "RankA", b"mii", b"bin")
        self.store.ranking_put_score(a["pid"], 7, 3, 1000)
        self.store.ranking_put_score(b["pid"], 7, 3, 1500)
        self.store.ranking_put_score(a["pid"], 7, 3, 1700)  # best score kept
        rows = self.store.ranking_get_scores(3, 7)
        self.assertEqual([r["pid"] for r in rows], [a["pid"], b["pid"]])
        self.assertEqual(rows[0]["score"], 1700)
        self.assertEqual(rows[0]["username"], "RankA")
        common = self.store.ranking_common(a["pid"], 7)
        self.assertEqual(common["mii"], b"mii")
        self.assertEqual(self.store.ranking_get_scores(3, 7, pids=[b["pid"]])[0]["pid"], b["pid"])

    def test_ranking_unique_id_and_u64_misc(self):
        a = self.store.create_account("uidranka", "secret1")
        b = self.store.create_account("uidrankb", "secret1")
        high_uid = 0x8000000000000005
        high_misc = 0xFFFFFFFFFFFFFFFE
        self.store.ranking_set_common(a["pid"], 0, "CardA", b"", b"card-bytes")
        # Scores with a different unique_id must not leak into uid=0 leaderboards.
        self.store.ranking_put_score(a["pid"], 0, 43, 123456, high_misc)
        self.store.ranking_put_score(b["pid"], high_uid, 43, 999999, 5)
        rows0 = self.store.ranking_get_scores(43, 0)
        self.assertEqual([r["pid"] for r in rows0], [a["pid"]])
        self.assertEqual(rows0[0]["misc"], high_misc)
        rows_hi = self.store.ranking_get_scores(43, high_uid)
        self.assertEqual([r["pid"] for r in rows_hi], [b["pid"]])
        self.assertEqual(rows_hi[0]["unique_id"], high_uid)
        self.assertEqual(rows_hi[0]["misc"], 5)
        # A lower score keeps the previous best score and its metadata.
        self.store.ranking_put_score(a["pid"], 0, 43, 10, 7)
        row = self.store.ranking_get_scores(43, 0)[0]
        self.assertEqual(row["score"], 123456)
        self.assertEqual(row["misc"], high_misc)
        # Common data from unique_id=0 is a fallback when a score uses another unique_id.
        self.store.ranking_set_common(a["pid"], 0, "CardA", b"", b"card-bytes")
        self.assertEqual(self.store.ranking_get_scores(43, 0)[0]["binary_data"], b"card-bytes")

    def test_ranking_import_dcode_golden_arena_floor(self):
        a = self.store.create_account("arenak", "secret1")
        blob = bytearray(26624)
        blob[0x40:0x54] = b"\x01" * 20  # pristine D-Code: floor 1 everywhere
        self.assertEqual(self.store.ranking_import_dcode(a["pid"], bytes(blob)), {})
        self.assertEqual(self.store.ranking_get_scores(53, 0), [])
        blob[0x40] = 2  # Normal route cleared first floor
        self.assertEqual(self.store.ranking_import_dcode(a["pid"], bytes(blob)), {53: 2})
        rows = self.store.ranking_get_scores(53, 0)
        self.assertEqual([(r["pid"], r["score"]) for r in rows], [(a["pid"], 2)])
        blob[0x40] = 1  # a lower re-upload must not downgrade the stored best floor
        self.store.ranking_import_dcode(a["pid"], bytes(blob))
        self.assertEqual(self.store.ranking_get_scores(53, 0)[0]["score"], 2)
        blob[0x43] = 9
        self.assertEqual(self.store.ranking_import_dcode(a["pid"], bytes(blob)), {53: 9})
        self.assertEqual(self.store.ranking_get_scores(53, 0)[0]["score"], 9)

    def test_referee(self):
        a = self.store.create_account("refa", "secret1")
        b = self.store.create_account("refb", "secret1")
        rid = self.store.referee_start_round(42, 1, [a["pid"], b["pid"]], a["pid"])
        self.assertGreater(rid, 0)
        self.assertEqual(self.store.referee_round_participants(rid), [a["pid"], b["pid"]])
        self.assertEqual(len(self.store.referee_not_summarized(a["pid"])), 1)

        class Result:
            def __init__(self, pid, win_loss, rating_change):
                self.pid = pid
                self.personal_round_result_flag = 0
                self.round_win_loss = win_loss
                self.rating_change = rating_change
                self.buffer = b"data"

        self.assertTrue(self.store.referee_end_round(rid, [Result(a["pid"], 0, 12), Result(b["pid"], 1, -12)]))
        sa = self.store.referee_get_stats(a["pid"], 1)
        sb = self.store.referee_get_stats(b["pid"], 1)
        self.assertEqual(sa["total_win"], 1)
        self.assertEqual(sa["rating_value"], 1512)
        self.assertEqual(sb["total_loss"], 1)
        self.assertEqual(len(self.store.referee_matches()), 1)
        self.store.referee_reset_stats(a["pid"])
        self.assertEqual(self.store.referee_get_stats(a["pid"], 99)["category"], 99)

    def test_audit(self):
        self.store.audit("admin@test", "ban", "42", "reason")
        entries = self.store.list_audit(10, "ban")
        self.assertEqual(len(entries), 1)
        self.assertEqual(entries[0]["target"], "42")


def _rmc_request(protocol, method, call_id, body):
    inner = bytes([0x80 | (protocol & 0x7F)]) + struct.pack("<II", call_id, method) + body
    return struct.pack("<I", len(inner)) + inner


def _rmc_response_ok(data):
    length = struct.unpack_from("<I", data, 0)[0]
    self_len = len(data) - 4
    if length != self_len:
        raise AssertionError(f"bad length {length} != {self_len}")
    proto = data[4] & 0x7F
    success = data[5]
    call_id, method = struct.unpack_from("<II", data, 6)
    return success == 1, call_id, method & 0x7FFF, data[14:]


class RmcTests(unittest.TestCase):
    def setUp(self):
        try:
            srv.nex_streams  # noqa: B018
            from nintendo.nex import ranking2, matchmaking  # noqa: F401
        except Exception as e:
            self.skipTest(f"NintendoClients unavailable: {e}")
        self.tmp = tempfile.TemporaryDirectory(prefix="p4au_rmc_test_")
        self.old_store = srv.STORE
        self.old_path = srv.STORE_PATH
        self.old_cfg = dict(srv.SERVER_CONFIG)
        srv.STORE_PATH = str(Path(self.tmp.name) / "rmc.db")
        srv.STORE = srv.Store(srv.STORE_PATH)
        self.pid = 123456
        self.session = srv.PrudpSession(DummyConn(), ("127.0.0.1", 12345))
        self.session.pid = self.pid
        self.session.connection_id = 1
        self.session.client = {"type": 10, "port": 31, "srv_port": 30}
        self.sent = []
        self.session.send_nex = lambda data: self.sent.append(data)
        self.call_id = 1

    def tearDown(self):
        srv.STORE.close()
        srv.STORE = self.old_store
        srv.STORE_PATH = self.old_path
        srv.SERVER_CONFIG.clear()
        srv.SERVER_CONFIG.update(self.old_cfg)
        self.tmp.cleanup()

    def dispatch(self, proto, method, body=b""):
        call_id = self.call_id
        self.call_id += 1
        req = {"request": True, "protocol": proto, "call_id": call_id, "method": method, "body": body}
        self.session.dispatch_nex(req)
        self.assertTrue(self.sent, "handler did not send a response")
        raw = self.sent.pop()
        return _rmc_response_ok(raw)

    def test_ranking2_put_get(self):
        from nintendo.nex import ranking2, streams
        s = self.session.settings
        out = streams.StreamOut(s)
        sc = ranking2.Ranking2ScoreData()
        sc.misc = 5
        sc.category = 11
        sc.score = 900
        out.list([sc], out.add)
        out.u64(0)
        ok, _, method, body = self.dispatch(0x7A, 1, out.get())
        self.assertTrue(ok)
        self.assertEqual(method, 1)

        out = streams.StreamOut(s)
        out.u32(0)
        out.pid(self.pid)
        out.u64(0)
        ok, _, method, body = self.dispatch(0x7A, 2, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        common = st.extract(ranking2.Ranking2CommonData)
        self.assertTrue(common.username)

        out = streams.StreamOut(s)
        param = ranking2.Ranking2GetParam()
        param.unique_id = 0
        param.pid = self.pid
        param.category = 11
        param.offset = 0
        param.count = 10
        param.sort_flags = 0
        param.option_flags = 0
        param.mode = 2
        param.seasons_to_go_back = 0
        out.add(param)
        ok, _, method, body = self.dispatch(0x7A, 5, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        info = st.extract(ranking2.Ranking2Info)
        self.assertEqual(len(info.data), 1)
        self.assertEqual(info.data[0].score, 900)
        self.assertEqual(info.data[0].pid, self.pid)
        self.assertEqual(info.data[0].rank, 1)

        out = streams.StreamOut(s)
        out.u32(11)
        ok, _, method, body = self.dispatch(0x7A, 7, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        setting = st.extract(ranking2.Ranking2CategorySetting)
        self.assertTrue(setting.score_order)

    def test_ranking2_by_pid_estimate_and_chart(self):
        from nintendo.nex import ranking2, streams
        s = self.session.settings
        other_pid = 654321
        srv.STORE.ranking_put_score(self.pid, 0, 22, 1200, 1)
        srv.STORE.ranking_put_score(other_pid, 0, 22, 900, 2)
        srv.STORE.ranking_set_common(other_pid, 0, "Rival", b"", b"x")

        out = streams.StreamOut(s)
        param = ranking2.Ranking2GetByListParam()
        param.category = 22
        param.offset = 0
        param.length = 10
        param.sort_flags = 0
        param.option_flags = 0
        param.seasons_to_go_back = 0
        out.add(param)
        out.list([self.pid, other_pid], out.pid)
        ok, _, method, body = self.dispatch(0x7A, 6, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        info = st.extract(ranking2.Ranking2Info)
        self.assertEqual([r.pid for r in info.data], [self.pid, other_pid])
        self.assertEqual(info.data[0].rank, 1)
        self.assertEqual(info.data[0].score, 1200)
        self.assertEqual(info.num_entries, 2)

        out = streams.StreamOut(s)
        inp = ranking2.Ranking2EstimateScoreRankInput()
        inp.category = 22
        inp.seasons_to_go_back = 0
        inp.score = 950
        out.add(inp)
        ok, _, method, body = self.dispatch(0x7A, 10, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        rank = st.extract(ranking2.Ranking2EstimateScoreRankOutput)
        self.assertEqual(rank.rank, 2)
        self.assertEqual(rank.length, 2)

        out = streams.StreamOut(s)
        cin = ranking2.Ranking2ChartInfoInput()
        cin.chart_index = 3
        cin.seasons_to_go_back = 0
        out.add(cin)
        ok, _, method, body = self.dispatch(0x7A, 8, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        chart = st.extract(ranking2.Ranking2ChartInfo)
        self.assertEqual(chart.category, 3)
        self.assertEqual(len(chart.quantities), 10)

    def test_ranking2_modes_offsets_by_pid_and_estimate(self):
        from nintendo.nex import ranking2, streams
        s = self.session.settings
        o1, o2, o3 = 900001, 900002, 900003
        for pid, score in [(self.pid, 30), (o1, 50), (o2, 12), (o3, 3)]:
            srv.STORE.ranking_put_score(pid, 0, 53, score, 0)
        srv.STORE.ranking_put_score(o1, 0, 43, 999, 0)  # different category must not leak

        def get_ranking(pid, mode=2, offset=0, count=10, uid=0, category=53):
            out = streams.StreamOut(s)
            p = ranking2.Ranking2GetParam()
            p.unique_id = uid
            p.pid = pid
            p.category = category
            p.offset = offset
            p.count = count
            p.sort_flags = 4
            p.option_flags = 0
            p.mode = mode
            p.seasons_to_go_back = 0
            out.add(p)
            ok, _, method, body = self.dispatch(0x7A, 5, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 5)
            st = streams.StreamIn(body, s)
            info = st.extract(ranking2.Ranking2Info)
            self.assertTrue(st.eof())
            return info

        info = get_ranking(self.pid, offset=1, count=2)
        self.assertEqual([r.pid for r in info.data], [self.pid, o2])
        self.assertEqual([r.rank for r in info.data], [2, 3])
        self.assertEqual(info.num_entries, 4)
        self.assertEqual(info.lowest_rank, 4)

        # GLOBAL_AROUND_SELF centres on the caller's entry instead of using the raw offset.
        info = get_ranking(o3, mode=1, offset=0, count=2)
        self.assertEqual([r.pid for r in info.data], [o2, o3])
        self.assertEqual([r.rank for r in info.data], [3, 4])
        self.assertEqual(info.num_entries, 4)

        # FRIENDS has no persisted friend graph yet: only the caller's own entry is returned.
        info = get_ranking(self.pid, mode=3, count=10)
        self.assertEqual([r.pid for r in info.data], [self.pid])
        self.assertEqual(info.data[0].rank, 1)
        self.assertEqual(info.num_entries, 1)

        # Category 53 does not include category 43 scores.
        info = get_ranking(self.pid, category=43)
        self.assertEqual([r.pid for r in info.data], [o1])
        self.assertEqual(info.data[0].score, 999)

        out = streams.StreamOut(s)
        param = ranking2.Ranking2GetByListParam()
        param.category = 53
        param.offset = 0
        param.length = 10
        param.sort_flags = 0
        param.option_flags = 0
        param.seasons_to_go_back = 0
        out.add(param)
        out.list([o3, self.pid, 777777], out.pid)
        ok, _, method, body = self.dispatch(0x7A, 6, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        info = st.extract(ranking2.Ranking2Info)
        self.assertEqual([r.pid for r in info.data], [o3, self.pid])
        self.assertEqual([r.rank for r in info.data], [4, 2])
        self.assertEqual(info.num_entries, 4)

        out = streams.StreamOut(s)
        inp = ranking2.Ranking2EstimateScoreRankInput()
        inp.category = 53
        inp.seasons_to_go_back = 0
        inp.score = 30
        out.add(inp)
        ok, _, method, body = self.dispatch(0x7A, 10, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        result = st.extract(ranking2.Ranking2EstimateScoreRankOutput)
        self.assertEqual(result.rank, 2)
        self.assertEqual(result.length, 4)

    def test_ranking2_u64_roundtrip_via_rpc(self):
        from nintendo.nex import ranking2, streams
        s = self.session.settings
        high_uid = 0x8000000000000007
        high_misc = 0xFFFFFFFFFFFFFFFF
        out = streams.StreamOut(s)
        sc = ranking2.Ranking2ScoreData()
        sc.misc = high_misc
        sc.category = 43
        sc.score = 123456
        out.list([sc], out.add)
        out.u64(high_uid)
        ok, _, method, _ = self.dispatch(0x7A, 1, out.get())
        self.assertTrue(ok)
        self.assertEqual(method, 1)

        def get_ranking(uid):
            out = streams.StreamOut(s)
            p = ranking2.Ranking2GetParam()
            p.unique_id = uid
            p.pid = self.pid
            p.category = 43
            p.offset = 0
            p.count = 10
            p.sort_flags = 4
            p.option_flags = 0
            p.mode = 2
            p.seasons_to_go_back = 0
            out.add(p)
            ok, _, _, body = self.dispatch(0x7A, 5, out.get())
            self.assertTrue(ok)
            st = streams.StreamIn(body, s)
            return st.extract(ranking2.Ranking2Info)

        info = get_ranking(high_uid)
        self.assertEqual(len(info.data), 1)
        self.assertEqual(info.data[0].unique_id, high_uid)
        self.assertEqual(info.data[0].misc, high_misc)
        self.assertEqual(info.data[0].score, 123456)
        self.assertEqual(get_ranking(0).num_entries, 0)

    def test_datastore_prepare_post_replaces_slot_and_get_metas_missing(self):
        from nintendo.nex import datastore, streams
        old_meta = dict(srv.DATASTORE_META)
        old_data = dict(srv.DATASTORE)
        old_next = srv.NEXT_DATA_ID
        try:
            srv.DATASTORE_META.clear()
            srv.DATASTORE.clear()
            srv.NEXT_DATA_ID = 900
            srv.DATASTORE_META[777] = {
                "name": "dcode", "size": 4, "data_type": 0, "owner": self.pid,
                "persistence_id": 1, "period": 90, "flag": 0, "meta_binary": "",
            }
            srv.DATASTORE[777] = b"old"
            srv.DATASTORE_META[778] = {
                "name": "other", "size": 4, "data_type": 0, "owner": 42,
                "persistence_id": 1, "period": 90, "flag": 0, "meta_binary": "",
            }
            srv.DATASTORE[778] = b"keep"

            p = datastore.DataStorePreparePostParam()
            p.size = 4
            p.name = "dcode"
            p.data_type = 0
            p.meta_binary = b""
            p.permission.permission = 0
            p.permission.recipients = []
            p.delete_permission.permission = 3
            p.delete_permission.recipients = []
            p.flag = 0
            p.period = 90
            p.refer_data_id = 0
            p.tags = []
            p.rating_init_param = []
            p.persistence_init_param.persistence_id = 1
            p.persistence_init_param.delete_last_object = True
            p.extra_data = []

            def prepare():
                out = streams.StreamOut(self.session.settings)
                out.add(p)
                ok, _, method, body = self.dispatch(0x73, 24, out.get())
                self.assertTrue(ok)
                self.assertEqual(method, 24)
                return streams.StreamIn(body, self.session.settings).extract(datastore.DataStoreReqPostInfo).data_id

            def complete(did, success):
                cp = datastore.DataStoreCompletePostParam()
                cp.data_id = did
                cp.success = success
                out = streams.StreamOut(self.session.settings)
                out.add(cp)
                ok, _, method, body = self.dispatch(0x73, 26, out.get())
                self.assertTrue(ok)
                self.assertEqual(method, 26)
                self.assertEqual(body, b"")

            def prepare_get():
                gp = datastore.DataStorePrepareGetParam()
                gp.data_id = 0
                gp.lock_id = 0
                gp.persistence_target.owner_id = self.pid
                gp.persistence_target.persistence_id = 1
                gp.access_password = 0
                gp.extra_data = []
                out = streams.StreamOut(self.session.settings)
                out.add(gp)
                ok, _, method, body = self.dispatch(0x73, 25, out.get())
                self.assertTrue(ok)
                self.assertEqual(method, 25)
                return streams.StreamIn(body, self.session.settings).extract(datastore.DataStoreReqGetInfo).data_id

            did = prepare()
            self.assertEqual(did, 900)
            # Preparing a replacement must not delete the current card/history before the upload completes.
            self.assertIn(777, srv.DATASTORE_META)
            self.assertIn(777, srv.DATASTORE)
            self.assertIn(did, srv.DATASTORE_META)
            self.assertTrue(srv.DATASTORE_META[did].get("pending"))
            self.assertIn(778, srv.DATASTORE_META)
            self.assertEqual(prepare_get(), 777)

            # Upload body arrives, then CompletePostObject commits the atomic slot replacement.
            srv.DATASTORE[did] = b"new!"
            srv.DATASTORE_META[did]["received"] = 4
            complete(did, True)
            self.assertNotIn(777, srv.DATASTORE_META)
            self.assertNotIn(777, srv.DATASTORE)
            self.assertIn(did, srv.DATASTORE_META)
            self.assertFalse(srv.DATASTORE_META[did].get("pending"))
            self.assertIn(778, srv.DATASTORE_META)
            self.assertEqual(prepare_get(), did)
            persisted = srv.STORE.load_datastore()
            self.assertIn(did, persisted)
            self.assertNotIn(777, persisted)
            self.assertEqual(persisted[did][1], b"new!")

            # A failed or interrupted replacement must keep the previous object and discard only the placeholder.
            did2 = prepare()
            self.assertEqual(did2, 901)
            self.assertEqual(prepare_get(), did)
            complete(did2, False)
            self.assertNotIn(did2, srv.DATASTORE_META)
            self.assertNotIn(did2, srv.DATASTORE)
            self.assertIn(did, srv.DATASTORE_META)
            self.assertEqual(prepare_get(), did)

            # A success without the HTTP body also keeps the old card instead of committing an empty object.
            did3 = prepare()
            complete(did3, True)
            self.assertNotIn(did3, srv.DATASTORE_META)
            self.assertIn(did, srv.DATASTORE_META)
            self.assertEqual(prepare_get(), did)

            gm = datastore.DataStoreGetMetaParam()
            gm.data_id = 0
            gm.persistence_target.owner_id = 0
            gm.persistence_target.persistence_id = 0
            gm.result_option = 0
            gm.access_password = 0
            out = streams.StreamOut(self.session.settings)
            out.list([did, 999], out.u64)
            out.add(gm)
            ok, _, method, body = self.dispatch(0x73, 9, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 9)
            st = streams.StreamIn(body, self.session.settings)
            metas = st.list(lambda: st.extract(datastore.DataStoreMetaInfo))
            results = st.list(st.result)
            self.assertEqual(len(metas), 2)
            self.assertEqual(metas[0].data_id, did)
            self.assertEqual(metas[1].data_id, 0)
            self.assertTrue(results[0].is_success())
            self.assertTrue(results[1].is_error())
        finally:
            srv.DATASTORE_META.clear()
            srv.DATASTORE_META.update(old_meta)
            srv.DATASTORE.clear()
            srv.DATASTORE.update(old_data)
            srv.NEXT_DATA_ID = old_next

    def test_datastore_complete_post_imports_dcode_golden_arena_floor(self):
        from nintendo.nex import datastore, streams
        old_meta = dict(srv.DATASTORE_META)
        old_data = dict(srv.DATASTORE)
        old_next = srv.NEXT_DATA_ID
        try:
            srv.DATASTORE_META.clear()
            srv.DATASTORE.clear()
            srv.NEXT_DATA_ID = 950
            blob = bytearray(26624)
            blob[0x40:0x54] = b"\x01" * 20
            blob[0x40] = 6
            srv.DATASTORE_META[950] = {
                "name": "dcode", "size": len(blob), "data_type": 0, "owner": self.pid,
                "persistence_id": 1, "period": 90, "flag": 0, "meta_binary": "",
            }
            srv.DATASTORE[950] = bytes(blob)
            param = datastore.DataStoreCompletePostParam()
            param.data_id = 950
            param.success = True
            out = streams.StreamOut(self.session.settings)
            out.add(param)
            ok, _, method, body = self.dispatch(0x73, 26, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 26)
            self.assertEqual(body, b"")
            rows = srv.STORE.ranking_get_scores(53, 0)
            self.assertEqual([(r["pid"], r["score"]) for r in rows], [(self.pid, 6)])
        finally:
            srv.DATASTORE_META.clear()
            srv.DATASTORE_META.update(old_meta)
            srv.DATASTORE.clear()
            srv.DATASTORE.update(old_data)
            srv.NEXT_DATA_ID = old_next

    def test_referee_round_flow(self):
        from nintendo.nex import matchmaking, streams
        s = self.session.settings
        out = streams.StreamOut(s)
        param = matchmaking.MatchmakeRefereeStartRoundParam()
        param.personal_data_category = 2
        param.gid = 77
        param.pids = [self.pid, 999]
        out.add(param)
        ok, _, method, body = self.dispatch(0x78, 1, out.get())
        self.assertTrue(ok)
        round_id = struct.unpack("<Q", body[:8])[0]
        self.assertGreater(round_id, 0)

        out = streams.StreamOut(s)
        out.u64(round_id)
        ok, _, method, body = self.dispatch(0x78, 5, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        pids = st.list(st.pid)
        self.assertEqual(pids, [self.pid, 999])

        out = streams.StreamOut(s)
        end = matchmaking.MatchmakeRefereeEndRoundParam()
        end.round_id = round_id
        r1 = matchmaking.MatchmakeRefereePersonalRoundResult()
        r1.pid = self.pid
        r1.personal_round_result_flag = 0
        r1.round_win_loss = 0
        r1.rating_change = 20
        r1.buffer = b"x"
        end.results = [r1]
        out.add(end)
        ok, _, method, body = self.dispatch(0x78, 3, out.get())
        self.assertTrue(ok)

        out = streams.StreamOut(s)
        target = matchmaking.MatchmakeRefereeStatsTarget()
        target.pid = self.pid
        target.category = 2
        out.add(target)
        ok, _, method, body = self.dispatch(0x78, 8, out.get())
        self.assertTrue(ok)
        st = streams.StreamIn(body, s)
        stats = st.extract(matchmaking.MatchmakeRefereeStats)
        self.assertEqual(stats.total_win, 1)
        self.assertEqual(stats.rating_value, 1520)

    def test_nat_endpoint_loopback_rewrite(self):
        old = list(srv.NAT_PENDING_ENDPOINTS)
        try:
            srv.NAT_PENDING_ENDPOINTS[:] = [(time.monotonic(), "127.0.0.1", 57072)]
            self.assertEqual(srv._consume_nat_endpoint("192.168.18.22"), ("192.168.18.22", 57072))
            self.assertEqual(srv.NAT_PENDING_ENDPOINTS, [])
            srv.NAT_PENDING_ENDPOINTS[:] = [(time.monotonic(), "192.168.18.2", 32789)]
            self.assertEqual(srv._consume_nat_endpoint("192.168.18.2"), ("192.168.18.2", 32789))
        finally:
            srv.NAT_PENDING_ENDPOINTS[:] = old

    def _notification(self, raw):
        from nintendo.nex import notification, streams
        self.assertEqual(raw[4] & 0x80, 0x80)
        self.assertEqual(raw[4] & 0x7F, 0x0E)
        _, rmc_method = struct.unpack_from("<II", raw, 5)
        self.assertEqual(rmc_method, 1)
        st = streams.StreamIn(raw[13:], self.session.settings)
        return st.extract(notification.NotificationEvent)

    def test_end_participation_migrates_owner_and_notifies_remaining(self):
        from nintendo.nex import streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 510
        other_pid = 987654
        other = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23456))
        other.pid = other_pid
        sent_other = []
        other.send_nex = lambda data: sent_other.append(data)
        sess = type("Sess", (), {"owner": self.pid, "host": self.pid, "num_participants": 2,
                                 "flags": 0x10})()
        try:
            srv.MATCH_SESSIONS[gid] = sess
            srv.MATCH_PARTICIPANTS[gid] = [self.pid, other_pid]
            srv.CONNECTIONS[other_pid] = other
            srv.CONNECTIONS[self.pid] = self.session
            out = streams.StreamOut(self.session.settings)
            out.u32(gid)
            out.string("bye")
            self.session.dispatch_nex({"request": True, "protocol": 0x32, "call_id": 70, "method": 1,
                                       "body": out.get()})
            ok, call_id, method, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(call_id, 70)
            self.assertEqual(body, b"\x01")
            self.assertEqual(sess.owner, other_pid)
            self.assertEqual(sess.host, other_pid)
            self.assertEqual(sess.num_participants, 1)
            self.assertEqual(srv.MATCH_PARTICIPANTS[gid], [other_pid])
            self.assertEqual(len(sent_other), 3)
            ev = self._notification(sent_other.pop(0))
            self.assertEqual(ev.type, 3008)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
            self.assertEqual(ev.param2, self.pid)
            self.assertEqual(ev.param3, 0)
            ev = self._notification(sent_other.pop(0))
            self.assertEqual(ev.type, 4000)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
            self.assertEqual(ev.param2, other_pid)
            ev = self._notification(sent_other.pop(0))
            self.assertEqual(ev.type, 110000)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
            # The remaining (now owner) player leaves too: the room is dissolved and it gets 109000.
            out = streams.StreamOut(self.session.settings)
            out.u32(gid)
            out.string("")
            other.dispatch_nex({"request": True, "protocol": 0x32, "call_id": 71, "method": 1,
                                "body": out.get()})
            ok, _, _, body = _rmc_response_ok(sent_other.pop(0))
            self.assertTrue(ok)
            self.assertEqual(body, b"\x01")
            self.assertNotIn(gid, srv.MATCH_SESSIONS)
            self.assertNotIn(gid, srv.MATCH_PARTICIPANTS)
            ev = self._notification(sent_other.pop(0))
            self.assertEqual(ev.type, 109000)
            self.assertEqual(ev.pid, other_pid)
            self.assertEqual(ev.param1, gid)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_p4au_guest_end_participation_notifies_leaver_and_owner(self):
        """P4AU rooms use flags 0x600: EndParticipation sends 3008 to every original participant,
        including the leaver, otherwise the leaver's UI hangs/crashes while the host updates slowly."""
        from nintendo.nex import notification, streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 513
        host_pid = 987660
        guest_pid = 987661
        host = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23460))
        guest = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23461))
        host.pid, guest.pid = host_pid, guest_pid
        host.client = {"type": 10, "port": 31, "srv_port": 30}
        guest.client = {"type": 10, "port": 32, "srv_port": 30}
        sent_host, sent_guest = [], []
        host.send_nex = lambda data: sent_host.append(data)
        guest.send_nex = lambda data: sent_guest.append(data)
        sess = type("Sess", (), {"owner": host_pid, "host": host_pid, "num_participants": 2,
                                 "flags": 0x600})()
        try:
            srv.MATCH_SESSIONS[gid] = sess
            srv.MATCH_PARTICIPANTS[gid] = [host_pid, guest_pid]
            srv.CONNECTIONS[host_pid] = host
            srv.CONNECTIONS[guest_pid] = guest
            out = streams.StreamOut(guest.settings)
            out.u32(gid)
            out.string("bye")
            guest.dispatch_nex({"request": True, "protocol": 0x32, "call_id": 80, "method": 1,
                                "body": out.get()})
            ok, call_id, method, body = _rmc_response_ok(sent_guest.pop(0))
            self.assertTrue(ok)
            self.assertEqual(call_id, 80)
            self.assertEqual(body, b"\x01")
            self.assertEqual(sess.owner, host_pid)
            self.assertEqual(sess.host, host_pid)
            self.assertEqual(sess.num_participants, 1)
            self.assertEqual(srv.MATCH_PARTICIPANTS[gid], [host_pid])
            self.assertEqual(len(sent_host), 1)
            self.assertEqual(len(sent_guest), 1)
            st = streams.StreamIn(sent_host.pop(0)[13:], host.settings)
            ev_host = st.extract(notification.NotificationEvent)
            st = streams.StreamIn(sent_guest.pop(0)[13:], guest.settings)
            ev_guest = st.extract(notification.NotificationEvent)
            for ev in (ev_host, ev_guest):
                self.assertEqual(ev.type, 3008)
                self.assertEqual(ev.pid, guest_pid)
                self.assertEqual(ev.param1, gid)
                self.assertEqual(ev.param2, guest_pid)
                self.assertEqual(ev.text, "bye")
                self.assertEqual(ev.param3, 0)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_p4au_owner_end_participation_dissolves_room(self):
        from nintendo.nex import notification, streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 514
        guest_pid = 987662
        guest = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23462))
        guest.pid = guest_pid
        guest.client = {"type": 10, "port": 32, "srv_port": 30}
        sent_guest = []
        guest.send_nex = lambda data: sent_guest.append(data)
        sess = type("Sess", (), {"owner": self.pid, "host": self.pid, "num_participants": 2, "flags": 0x600})()
        try:
            srv.MATCH_SESSIONS[gid] = sess
            srv.MATCH_PARTICIPANTS[gid] = [self.pid, guest_pid]
            srv.CONNECTIONS[self.pid] = self.session
            srv.CONNECTIONS[guest_pid] = guest
            out = streams.StreamOut(self.session.settings)
            out.u32(gid)
            out.string("host leaves")
            self.session.dispatch_nex({"request": True, "protocol": 0x32, "call_id": 81, "method": 1,
                                       "body": out.get()})
            ok, _, _, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(body, b"\x01")
            self.assertNotIn(gid, srv.MATCH_SESSIONS)
            self.assertNotIn(gid, srv.MATCH_PARTICIPANTS)
            self.assertEqual(len(sent_guest), 1)
            st = streams.StreamIn(sent_guest.pop(0)[13:], guest.settings)
            ev = st.extract(notification.NotificationEvent)
            self.assertEqual(ev.type, 109000)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_cancel_participation_notifies_remaining(self):
        from nintendo.nex import streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 511
        other_pid = 987655
        other = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23457))
        other.pid = other_pid
        sent_other = []
        other.send_nex = lambda data: sent_other.append(data)
        sess = type("Sess", (), {"owner": other_pid, "host": other_pid, "num_participants": 2})()
        try:
            srv.MATCH_SESSIONS[gid] = sess
            srv.MATCH_PARTICIPANTS[gid] = [other_pid, self.pid]
            srv.CONNECTIONS[other_pid] = other
            srv.CONNECTIONS[self.pid] = self.session
            out = streams.StreamOut(self.session.settings)
            out.u32(gid)
            out.string("cancel")
            self.session.dispatch_nex({"request": True, "protocol": 0x15, "call_id": 72, "method": 12,
                                       "body": out.get()})
            ok, call_id, method, _ = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(call_id, 72)
            self.assertEqual(sess.num_participants, 1)
            self.assertEqual(srv.MATCH_PARTICIPANTS[gid], [other_pid])
            ev = self._notification(sent_other.pop(0))
            self.assertEqual(ev.type, 3002)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_disconnect_notifies_every_remaining_participant(self):
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 512
        p2, p3 = 987656, 987657
        s2 = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23458))
        s3 = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23459))
        s2.pid, s3.pid = p2, p3
        sent2, sent3 = [], []
        s2.send_nex = lambda data: sent2.append(data)
        s3.send_nex = lambda data: sent3.append(data)
        sess = type("Sess", (), {"owner": self.pid, "host": self.pid, "num_participants": 3,
                                 "flags": 0x10})()
        try:
            srv.MATCH_SESSIONS[gid] = sess
            srv.MATCH_PARTICIPANTS[gid] = [self.pid, p2, p3]
            srv.CONNECTIONS[self.pid] = self.session
            srv.CONNECTIONS[p2] = s2
            srv.CONNECTIONS[p3] = s3
            self.session.cleanup()
            self.assertEqual(sess.owner, p2)
            self.assertEqual(sess.host, p2)
            self.assertEqual(sess.num_participants, 2)
            for sent in (sent2, sent3):
                self.assertEqual(len(sent), 3)
                ev = self._notification(sent.pop(0))
                self.assertEqual(ev.type, 3007)
                self.assertEqual(ev.pid, self.pid)
                self.assertEqual(ev.param1, gid)
                self.assertEqual(ev.param2, self.pid)
                self.assertEqual(ev.param3, 0)
                ev = self._notification(sent.pop(0))
                self.assertEqual(ev.type, 4000)
                self.assertEqual(ev.param1, gid)
                self.assertEqual(ev.param2, p2)
                ev = self._notification(sent.pop(0))
                self.assertEqual(ev.type, 110000)
                self.assertEqual(ev.param1, gid)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_room_quick_message_relays_to_all_participants(self):
        from nintendo.nex import common, messaging, streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        gid = 513
        guest_pid = 987658
        guest = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23463))
        guest.pid = guest_pid
        guest.client = {"type": 10, "port": 32, "srv_port": 30}
        sent_guest = []
        guest.send_nex = lambda data: sent_guest.append(data)
        try:
            srv.MATCH_SESSIONS[gid] = type("Sess", (), {"owner": self.pid, "host": self.pid})()
            srv.MATCH_PARTICIPANTS[gid] = [self.pid, guest_pid]
            srv.CONNECTIONS[self.pid] = self.session
            srv.CONNECTIONS[guest_pid] = guest

            msg = messaging.BinaryMessage()
            msg.id = 0
            msg.parent_id = 0
            msg.sender = 0
            msg.reception_time = common.DateTime.never()
            msg.life_time = 0
            msg.flags = 1
            msg.subject = ""
            msg.sender_name = ""
            msg.recipient.type = 2
            msg.recipient.pid = 0
            msg.recipient.gid = gid
            msg.body = "^t:00".encode("utf-16le") + b"\x00\x00"
            out = streams.StreamOut(self.session.settings)
            out.anydata(msg)
            self.session.dispatch_nex({"request": True, "protocol": 0x1B, "call_id": 50, "method": 1,
                                       "body": out.get()})
            # The sender (its own chat log) and the guest get a server push; the sender also gets the empty
            # RMC result that releases its next chat message (without it only one message is sent).
            self.assertEqual(len(self.sent), 2)
            self.assertEqual(len(sent_guest), 1)
            host_push = self.sent.pop(0)
            for raw in (host_push, sent_guest.pop(0)):
                self.assertEqual(raw[4] & 0x80, 0x80)
                self.assertEqual(raw[4] & 0x7F, 0x1B)
                _, rmc_method = struct.unpack_from("<II", raw, 5)
                self.assertEqual(rmc_method, 1)
                st = streams.StreamIn(raw[13:], self.session.settings)
                delivered = st.anydata()
                self.assertIsInstance(delivered, messaging.BinaryMessage)
                self.assertEqual(delivered.sender, self.pid)
                self.assertEqual(delivered.flags, 1)
                self.assertEqual(delivered.recipient.type, 2)
                self.assertEqual(delivered.recipient.gid, gid)
                self.assertEqual(delivered.body, msg.body)
                self.assertTrue(delivered.sender_name)
                self.assertGreater(delivered.reception_time.value(), 0)
            ok, call_id, method, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(call_id, 50)
            self.assertEqual(method, 1)
            self.assertEqual(body, b"")
            # A second message in the same room must relay as well (no one-message limit).
            self.session.dispatch_nex({"request": True, "protocol": 0x1B, "call_id": 51, "method": 1,
                                       "body": out.get()})
            self.assertEqual(len(self.sent), 2)
            self.assertEqual(len(sent_guest), 1)
            ok, call_id, method, _ = _rmc_response_ok(self.sent.pop(1))
            self.assertTrue(ok)
            self.assertEqual(call_id, 51)
            self.assertEqual(method, 1)
            self.assertEqual(len(self.sent), 1)
            self.assertEqual(self.sent.pop(0)[4] & 0x7F, 0x1B)
            self.assertEqual(self.sent, [])
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_messaging_deliver_message_response_and_push(self):
        from nintendo.nex import common, messaging, streams
        old_conns = dict(srv.CONNECTIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        gid = 514
        guest_pid = 987659
        guest = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23464))
        guest.pid = guest_pid
        guest.client = {"type": 10, "port": 33, "srv_port": 30}
        sent_guest = []
        guest.send_nex = lambda data: sent_guest.append(data)
        try:
            srv.MATCH_PARTICIPANTS[gid] = [self.pid, guest_pid]
            srv.CONNECTIONS[self.pid] = self.session
            srv.CONNECTIONS[guest_pid] = guest
            msg = messaging.TextMessage()
            msg.id = 0
            msg.parent_id = 0
            msg.sender = 0
            msg.reception_time = common.DateTime.never()
            msg.life_time = 0
            msg.flags = 0
            msg.subject = ""
            msg.sender_name = ""
            msg.recipient.type = 2
            msg.recipient.pid = 0
            msg.recipient.gid = gid
            msg.body = "hola"
            out = streams.StreamOut(self.session.settings)
            out.anydata(msg)
            self.session.dispatch_nex({"request": True, "protocol": 0x17, "call_id": 51, "method": 1,
                                       "body": out.get()})
            ok, _, method, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(method, 1)
            st = streams.StreamIn(body, self.session.settings)
            modified = st.anydata()
            self.assertIsInstance(modified, messaging.TextMessage)
            self.assertEqual(modified.sender, self.pid)
            self.assertEqual(modified.body, "hola")
            self.assertEqual(st.list(st.u32), [])
            self.assertEqual(st.list(st.pid), [self.pid, guest_pid])
            self.assertEqual(len(self.sent), 1)  # push to sender after the RMC response
            self.assertEqual(len(sent_guest), 1)
            for raw in (self.sent.pop(0), sent_guest.pop(0)):
                self.assertEqual(raw[4] & 0x7F, 0x1B)
                st = streams.StreamIn(raw[13:], self.session.settings)
                self.assertIsInstance(st.anydata(), messaging.TextMessage)
        finally:
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_datastore_get_meta_by_persistence_slot(self):
        from nintendo.nex import datastore, streams
        old_meta = dict(srv.DATASTORE_META)
        old_data = dict(srv.DATASTORE)
        old_next = srv.NEXT_DATA_ID
        try:
            srv.DATASTORE_META.clear()
            srv.DATASTORE.clear()
            srv.DATASTORE_META[100] = {
                "name": "rank", "size": 4, "data_type": 0, "owner": self.pid,
                "persistence_id": 2, "period": 90, "flag": 0, "meta_binary": "",
            }
            srv.DATASTORE[100] = b"abcd"
            param = datastore.DataStoreGetMetaParam()
            param.data_id = 0
            param.persistence_target.owner_id = self.pid
            param.persistence_target.persistence_id = 2
            param.result_option = 0
            param.access_password = 0
            out = streams.StreamOut(self.session.settings)
            out.add(param)
            ok, _, method, body = self.dispatch(0x73, 8, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 8)
            st = streams.StreamIn(body, self.session.settings)
            meta = st.extract(datastore.DataStoreMetaInfo)
            self.assertEqual(meta.data_id, 100)
            self.assertEqual(meta.name, "rank")
            self.assertEqual(meta.meta_binary, b"")

            param.persistence_target.persistence_id = 3
            out = streams.StreamOut(self.session.settings)
            out.add(param)
            self.session.dispatch_nex({"request": True, "protocol": 0x73, "call_id": 88, "method": 8,
                                       "body": out.get()})
            ok, _, _, _ = _rmc_response_ok(self.sent.pop(0))
            self.assertFalse(ok)
        finally:
            srv.DATASTORE_META.clear()
            srv.DATASTORE_META.update(old_meta)
            srv.DATASTORE.clear()
            srv.DATASTORE.update(old_data)
            srv.NEXT_DATA_ID = old_next

    def test_datastore_post_meta_binary_rank_slot(self):
        from nintendo.nex import datastore, streams
        old_meta = dict(srv.DATASTORE_META)
        old_data = dict(srv.DATASTORE)
        old_next = srv.NEXT_DATA_ID
        try:
            srv.DATASTORE_META.clear()
            srv.DATASTORE.clear()
            srv.NEXT_DATA_ID = 500
            payload = bytes(range(256)) * 4  # 1024 bytes like P4AU's "rank" object

            def make_param(blob):
                p = datastore.DataStorePreparePostParam()
                p.size = 0
                p.name = "rank"
                p.data_type = 0
                p.meta_binary = blob
                p.permission.permission = 0
                p.permission.recipients = []
                p.delete_permission.permission = 3
                p.delete_permission.recipients = []
                p.flag = 0
                p.period = 90
                p.refer_data_id = 0
                p.tags = []
                p.rating_init_param = []
                p.persistence_init_param.persistence_id = 2
                p.persistence_init_param.delete_last_object = True
                p.extra_data = []
                return p

            out = streams.StreamOut(self.session.settings)
            out.add(make_param(payload))
            ok, _, method, body = self.dispatch(0x73, 21, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 21)
            st = streams.StreamIn(body, self.session.settings)
            data_id = st.u64()
            self.assertEqual(data_id, 500)
            self.assertEqual(srv.DATASTORE_META[data_id]["name"], "rank")
            self.assertEqual(srv.DATASTORE_META[data_id]["owner"], self.pid)
            self.assertEqual(srv.DATASTORE_META[data_id]["persistence_id"], 2)
            self.assertEqual(srv._meta_binary_bytes(srv.DATASTORE_META[data_id]), payload)

            # GetMeta by persistence slot returns the 1024-byte meta_binary.
            gp = datastore.DataStoreGetMetaParam()
            gp.data_id = 0
            gp.persistence_target.owner_id = self.pid
            gp.persistence_target.persistence_id = 2
            out = streams.StreamOut(self.session.settings)
            out.add(gp)
            ok, _, _, body = self.dispatch(0x73, 8, out.get())
            self.assertTrue(ok)
            st = streams.StreamIn(body, self.session.settings)
            meta = st.extract(datastore.DataStoreMetaInfo)
            self.assertEqual(meta.data_id, data_id)
            self.assertEqual(meta.meta_binary, payload)

            # Updating the existing object uses PostMetaBinaryWithDataId (41, empty result).
            payload2 = b"\x55" * 1024
            out = streams.StreamOut(self.session.settings)
            out.u64(data_id)
            out.add(make_param(payload2))
            ok, cid, method, body = self.dispatch(0x73, 41, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 41)
            self.assertEqual(body, b"")
            self.assertEqual(srv._meta_binary_bytes(srv.DATASTORE_META[data_id]), payload2)
        finally:
            srv.DATASTORE_META.clear()
            srv.DATASTORE_META.update(old_meta)
            srv.DATASTORE.clear()
            srv.DATASTORE.update(old_data)
            srv.NEXT_DATA_ID = old_next

    def test_ranked_auto_matchmake_pairs_and_reuses_session(self):
        from nintendo.nex import matchmaking as mm, notification, streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        old_conns = dict(srv.CONNECTIONS)
        srv.MATCH_SESSIONS.clear()
        srv.MATCH_PARTICIPANTS.clear()
        srv.CONNECTIONS.clear()
        other_pid = 987660
        other = srv.PrudpSession(DummyConn(), ("127.0.0.1", 23465))
        other.pid = other_pid
        other.client = {"type": 10, "port": 34, "srv_port": 30}
        sent_other = []
        other.send_nex = lambda data: sent_other.append(data)
        srv.CONNECTIONS[self.pid] = self.session
        srv.CONNECTIONS[other_pid] = other

        def make_param():
            p = mm.AutoMatchmakeParam()
            s = p.session
            s.min_participants, s.max_participants = 1, 2
            s.game_mode = 0
            s.attribs = [769, 4, 0, 0, 0, 0]
            s.flags = 0x600
            s.open_participation = True
            s.matchmake_system = 1
            s.application_data = b"P-card"
            p.participants = []
            p.gid_for_participation_check = 0
            p.options = 0
            p.join_message = ""
            p.num_participants = 1
            c = mm.MatchmakeSessionSearchCriteria()
            c.game_mode = "0"
            c.attribs = ["769", "4", "0,3", "", "", ""]
            c.min_participants, c.max_participants = "1", "2"
            c.matchmake_system = "1"
            c.vacant_only = True
            c.exclude_non_host_pid = True
            c.selection_method = 1
            p.search_criteria = [c]
            p.target_gids = []
            return p

        def call_ranked(sock, sent, call_id, param):
            out = streams.StreamOut(sock.settings)
            out.add(param)
            sock.dispatch_nex({"request": True, "protocol": 0x6D, "call_id": call_id, "method": 40,
                               "body": out.get()})

        try:
            self.sent.clear()
            call_ranked(self.session, self.sent, 60, make_param())
            ok, cid, meth, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(cid, 60)
            self.assertEqual(meth, 40)
            st = streams.StreamIn(body, self.session.settings)
            sess_a = st.extract(mm.MatchmakeSession)
            gid = sess_a.id
            self.assertGreater(gid, 0)
            self.assertEqual(sess_a.owner, self.pid)
            self.assertEqual(sess_a.num_participants, 1)
            self.assertEqual(sess_a.game_mode, 0)
            self.assertEqual(sess_a.attribs, [769, 4, 0, 0, 0, 0])
            # Self notification about being registered, sent after the RMC response.
            ev = self._notification(self.sent.pop(0))
            self.assertEqual(ev.type, 3001)
            self.assertEqual(ev.param1, gid)

            call_ranked(other, sent_other, 61, make_param())
            ok, cid, meth, body = _rmc_response_ok(sent_other.pop(0))
            self.assertTrue(ok)
            st = streams.StreamIn(body, other.settings)
            sess_b = st.extract(mm.MatchmakeSession)
            self.assertEqual(sess_b.id, gid)
            self.assertEqual(sess_b.num_participants, 2)
            # Broadcaster gets 3001 about guest; guest gets 3001 about itself + existing participant.
            self.assertEqual(len(self.sent), 1)
            ev = self._notification(self.sent.pop(0))
            self.assertEqual((ev.type, ev.pid, ev.param1), (3001, other_pid, gid))
            self.assertEqual(len(sent_other), 2)

            # Polling again from the first player returns the same full session, without creating a new one.
            call_ranked(self.session, self.sent, 62, make_param())
            ok, cid, meth, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            st = streams.StreamIn(body, self.session.settings)
            sess_a2 = st.extract(mm.MatchmakeSession)
            self.assertEqual(sess_a2.id, gid)
            self.assertEqual(sess_a2.num_participants, 2)
            self.assertEqual(len(srv.MATCH_SESSIONS), 1)
            self.assertEqual(sorted(srv.MATCH_PARTICIPANTS[gid]), sorted([self.pid, other_pid]))
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)
            srv.CONNECTIONS.clear()
            srv.CONNECTIONS.update(old_conns)

    def test_nat_endpoint_fifo_per_client_burst(self):
        old = list(srv.NAT_PENDING_ENDPOINTS)
        try:
            now = time.monotonic()
            srv.NAT_PENDING_ENDPOINTS[:] = (
                [(now, "127.0.0.1", 33554)] * 3 + [(now, "127.0.0.1", 51338)] * 3
            )
            self.assertEqual(srv._consume_nat_endpoint("192.168.18.22"), ("192.168.18.22", 33554))
            self.assertEqual(srv._consume_nat_endpoint("192.168.18.22"), ("192.168.18.22", 51338))
            self.assertIsNone(srv._consume_nat_endpoint("192.168.18.22"))
            srv.NAT_PENDING_ENDPOINTS[:] = (
                [(now, "203.0.113.5", 40001)] * 2 + [(now, "203.0.113.5", 40002)] * 2
            )
            self.assertEqual(srv._consume_nat_endpoint("203.0.113.5"), ("203.0.113.5", 40001))
            self.assertEqual(srv._consume_nat_endpoint("203.0.113.5"), ("203.0.113.5", 40002))
        finally:
            srv.NAT_PENDING_ENDPOINTS[:] = old

    def test_unregister_ranked_gathering_is_silent(self):
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        gid = 777
        try:
            srv.MATCH_SESSIONS[gid] = type("Sess", (), {"owner": self.pid, "ranked": True})()
            srv.MATCH_PARTICIPANTS[gid] = [self.pid]
            self.sent.clear()
            req = {"request": True, "protocol": 0x15, "call_id": 93, "method": 2,
                   "body": struct.pack("<I", gid)}
            self.session.dispatch_nex(req)
            self.assertEqual(len(self.sent), 1)  # only the bool result, no 109000 notification
            ok, cid, method, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(cid, 93)
            self.assertEqual(method, 2)
            self.assertEqual(body, b"\x01")
            self.assertNotIn(gid, srv.MATCH_SESSIONS)
            self.assertNotIn(gid, srv.MATCH_PARTICIPANTS)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)

    def test_friends_v2_lists_requests_and_accept(self):
        from nintendo.nex import common as nex_common, friends, streams
        old_profiles = dict(srv.FRIEND_PROFILES)
        old_blacklist = {k: dict(v) for k, v in srv.FRIEND_BLACKLIST.items()}
        try:
            srv.FRIEND_PROFILES.clear()
            srv.FRIEND_BLACKLIST.clear()
            store = srv.STORE
            accepted = store.create_account("friendok", "secret1", "Rival")
            incoming = store.create_account("friendin", "secret1", "Incoming")
            outgoing = store.create_account("friendout", "secret1", "Outgoing")
            by_name = store.create_account("friendname", "secret1", "ByName")
            # accepted friend (reverse pending accepted by us)
            self.assertEqual(store.add_friend_request(accepted["pid"], self.pid), "pending")
            store.accept_friend_request(self.pid, accepted["pid"])
            # one incoming and one outgoing pending request
            store.add_friend_request(incoming["pid"], self.pid)
            store.add_friend_request(self.pid, outgoing["pid"])

            s = self.session.settings
            nna = friends.NNAInfo()
            nna.principal_info.pid = self.pid
            nna.principal_info.nnid = "Me"
            nna.principal_info.mii.name = "Me"
            nna.principal_info.mii.data = b""
            nna.principal_info.unk = 2
            pres = friends.NintendoPresenceV2()
            pres.is_online = True
            out = streams.StreamOut(s)
            out.add(nna)
            out.add(pres)
            out.datetime(nex_common.DateTime.make(2000, 1, 1))
            ok, _, method, body = self.dispatch(0x66, 1, out.get())
            self.assertTrue(ok)
            self.assertEqual(method, 1)
            st = streams.StreamIn(body, s)
            pref = st.extract(friends.PrincipalPreference)
            comment = st.extract(friends.Comment)
            friends_list = st.list(lambda: st.extract(friends.FriendInfo))
            sent_list = st.list(lambda: st.extract(friends.FriendRequest))
            recv_list = st.list(lambda: st.extract(friends.FriendRequest))
            blacklist = st.list(lambda: st.extract(friends.BlacklistedPrincipal))
            unk1 = st.bool()
            notifications = st.list(lambda: st.extract(friends.PersistentNotification))
            unk2 = st.bool()
            self.assertTrue(st.eof())
            self.assertIsNotNone(pref)
            self.assertIsNotNone(comment)
            self.assertEqual([int(f.nna_info.principal_info.pid) for f in friends_list], [accepted["pid"]])
            self.assertEqual(friends_list[0].nna_info.principal_info.nnid, "Rival")
            self.assertEqual([int(r.principal_info.pid) for r in sent_list], [outgoing["pid"]])
            self.assertEqual([int(r.principal_info.pid) for r in recv_list], [incoming["pid"]])
            self.assertEqual(blacklist, [])
            self.assertFalse(unk1)
            self.assertEqual(notifications, [])
            self.assertFalse(unk2)
            request_id = recv_list[0].message.friend_request_id
            self.assertNotEqual(request_id, 0)

            # accept the incoming request -> returns FriendInfo and updates the SQLite graph
            out = streams.StreamOut(s)
            out.u64(request_id)
            ok, _, method, body = self.dispatch(0x66, 7, out.get())
            self.assertTrue(ok)
            st = streams.StreamIn(body, s)
            info = st.extract(friends.FriendInfo)
            self.assertEqual(int(info.nna_info.principal_info.pid), incoming["pid"])
            self.assertTrue(st.eof())
            self.assertIn(incoming["pid"], store.friend_pids(self.pid))

            # add by account name -> FriendRequest + FriendInfo
            out = streams.StreamOut(s)
            out.string("friendname")
            ok, _, method, body = self.dispatch(0x66, 3, out.get())
            self.assertTrue(ok)
            st = streams.StreamIn(body, s)
            req_obj = st.extract(friends.FriendRequest)
            info_obj = st.extract(friends.FriendInfo)
            self.assertTrue(st.eof())
            self.assertEqual(int(info_obj.nna_info.principal_info.pid), by_name["pid"])
            self.assertEqual(req_obj.message.friend_request_id, srv._friend_request_id(self.pid, by_name["pid"]))
            self.assertIn(by_name["pid"], [x["pid"] for x in store.list_friend_requests(self.pid)[1]])
        finally:
            srv.FRIEND_PROFILES.clear()
            srv.FRIEND_PROFILES.update(old_profiles)
            srv.FRIEND_BLACKLIST.clear()
            srv.FRIEND_BLACKLIST.update(old_blacklist)

    def test_unregister_gathering_notifies_owner(self):
        from nintendo.nex import notification, streams
        old_sessions = dict(srv.MATCH_SESSIONS)
        old_parts = {k: list(v) for k, v in srv.MATCH_PARTICIPANTS.items()}
        gid = 4242
        try:
            srv.MATCH_SESSIONS[gid] = type("Sess", (), {"owner": self.pid})()
            srv.MATCH_PARTICIPANTS[gid] = [self.pid]
            req = {"request": True, "protocol": 0x15, "call_id": 33, "method": 2,
                   "body": struct.pack("<I", gid)}
            self.session.dispatch_nex(req)
            self.assertEqual(len(self.sent), 2)
            ok, call_id, method, body = _rmc_response_ok(self.sent.pop(0))
            self.assertTrue(ok)
            self.assertEqual(call_id, 33)
            self.assertEqual(method, 2)
            self.assertEqual(body, b"\x01")
            self.assertNotIn(gid, srv.MATCH_SESSIONS)
            self.assertNotIn(gid, srv.MATCH_PARTICIPANTS)
            raw = self.sent.pop(0)
            self.assertEqual(raw[4] & 0x80, 0x80)
            self.assertEqual(raw[4] & 0x7F, 0x0E)
            _, rmc_method = struct.unpack_from("<II", raw, 5)
            self.assertEqual(rmc_method, 1)
            st = streams.StreamIn(raw[13:], self.session.settings)
            ev = st.extract(notification.NotificationEvent)
            self.assertEqual(ev.type, 109000)
            self.assertEqual(ev.pid, self.pid)
            self.assertEqual(ev.param1, gid)
        finally:
            srv.MATCH_SESSIONS.clear()
            srv.MATCH_SESSIONS.update(old_sessions)
            srv.MATCH_PARTICIPANTS.clear()
            srv.MATCH_PARTICIPANTS.update(old_parts)


if __name__ == "__main__":
    unittest.main(verbosity=2)
