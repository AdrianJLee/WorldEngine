"""Schema and arithmetic unit tests only. No host, captured results or file writes."""

import contextlib
import io
import json
import unittest
from copy import deepcopy
from pathlib import Path

import score


def intervals(count, ms=10):
    return [score.Frame(i + 1, i * ms, ms) for i in range(count)]


class TimingTests(unittest.TestCase):
    def test_nearest_rank_and_disjoint_outliers(self):
        self.assertEqual(score.percentile99([1] * 99 + [2]), 1)
        self.assertEqual(score.percentile99([1] * 98 + [2]), 2)
        rows = [score.Frame(i, i * 10, 20 if i == 7 else 10, 20 if i == 8 else 10)
                for i in range(100)]
        stats = score.metrics(rows)
        self.assertEqual((stats["host_p99_ms"], stats["swap_p99_ms"]), (10, 10))
        self.assertEqual((stats["p99_ms"], stats["longest_over_budget"]), (20, 2))
        self.assertAlmostEqual(stats["fps"], 100000 / 1010)

    def test_rare_group_cannot_be_diluted(self):
        rows = intervals(1000)
        rows[0] = score.Frame(1, 0, 15, 20)
        self.assertTrue(score.smooth(score.metrics(rows)))
        for group in ("effective_cut", "new_tear", "four_reacting"):
            self.assertFalse(score.grouped(rows, {group: {0, 1}})[group]["passed"])
            with self.assertRaisesRegex(ValueError, group):
                score.grouped(rows, {group: set()})

    def test_average_and_peak_are_separate_gates(self):
        self.assertFalse(score.smooth(score.metrics(intervals(100, 16.67))))
        rows = intervals(100)
        rows[0] = score.Frame(1, 0, 33.33)
        self.assertTrue(score.smooth(score.metrics(rows)))
        rows[0] = score.Frame(1, 0, 33.331)
        self.assertFalse(score.smooth(score.metrics(rows)))

    def test_bad_host_frames(self):
        header = "frame,start_ms,interval_ms,begin_ms,update_ms,ui_ms,present_ms,window_ms,window_return_us\n"
        first = "1,0,5,1,1,1,1,1,5000\n"
        for bad in ("3,5,5,1,1,1,1,1,10000", "2,5,6,1,1,1,1,1,10000",
                    "2,6,5,1,1,1,1,1,10000", "2,5,5,1,1,1,nan,1,10000",
                    "2,5,5,1,1,1,1,1,90000", "2,5,5,1,1,1,1,1,4000"):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                score.read_frames(io.StringIO(header + first + bad))
        with self.assertRaises(ValueError):
            score.read_frames(io.StringIO(header))

    def test_backend_and_present_fail_closed(self):
        vk = "RHI backend initialized: vulkan"
        gl = "RHI backend initialized: opengl"
        one = "[present-timing] frame=1 interval_ms=17 wait_ms=0 deferred=1 returned_us=50000"
        two = "[present-timing] frame=2 interval_ms=10 wait_ms=0 deferred=0 returned_us=90000"
        for lines in ([], [gl], [vk, gl], [vk, one], [vk, one, one], [vk, two], [vk, one, two],
                      ["Requested backend 'vulkan' unavailable (error); falling back to OpenGL", gl]):
            with self.subTest(lines=lines), self.assertRaises(ValueError):
                score.join_log(intervals(3), lines, "vulkan")
        for marker in ("Vulkan device created: mismatch", "[character-control]", "[error]"):
            with self.subTest(marker=marker), self.assertRaises(ValueError):
                score.join_log(intervals(3), [gl, marker], "opengl", formal=True)

    def test_json_errors_and_exit_codes(self):
        for args, code in ((["formal", str(Path(__file__).parent)], 1),
                           (["baseline", "--backend", "opengl"], 2), ([], 2)):
            with contextlib.redirect_stdout(io.StringIO()) as output:
                self.assertEqual(score.main(args), code)
            result = json.loads(output.getvalue())
            self.assertIs(result["formal_passed"], False)
            if code == 1:
                self.assertEqual(len(result["missing"]), 16)
        with self.assertRaisesRegex(ValueError, "duplicate"):
            score.unique_object([("id", 1), ("id", 2)])


def workload():
    """Minimal domain records for negative validator cases, without a timing trace."""
    npcs = [f"npc{i}" for i in range(50)]
    cores = ["a", "b"]
    actors = [dict(id=c, layers=["inner", "outer"], high=["chest", "abdomen", "hips", "thighs"],
                   interlayer_ns=1, body_ns=1) for c in cores]
    reactions = [dict(npc=name, other="a", impulse_ns=1, full_body=True, support_changed=False,
                      pose_delta=1, impact_step=1) for name in npcs[:4]]
    tick = dict(step=1, new_tears=0, cores=actors, reactions=reactions)
    frame = dict(frame=1, active_npcs=npcs, near=npcs[:8], steps=[tick], due_step=1, pending=0,
                 render_size=score.SIZES[0])
    return dict(size=score.SIZES[0], previous_step=0, cores=cores, frames=[frame],
                dropped_inputs=0, dropped_steps=0, hidden_fragments=0)


class WorkloadTests(unittest.TestCase):
    def test_four_in_one_host_frame_but_split_across_ticks(self):
        data = workload()
        frame = data["frames"][0]
        first, = frame["steps"]
        second = deepcopy(first)
        first["reactions"] = first["reactions"][:2]
        second.update(step=2, reactions=second["reactions"][2:])
        frame.update(steps=[first, second], due_step=2)
        with self.assertRaisesRegex(ValueError, "same fixed step"):
            score.check_load(data, intervals(1), 60)

    def test_inactive_or_incomplete_load(self):
        for field, value in (("render_size", "1280x720"), ("active_npcs", []),
                             ("near", ["npc0"] * 8), ("frame", 2), ("due_step", 2), ("pending", 1)):
            data = workload()
            data["frames"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                score.check_load(data, intervals(1), 60)
        for field, value in (("layers", ["outer"]), ("high", ["chest"]), ("body_ns", 0),
                             ("interlayer_ns", 0), ("body_ns", float("nan")), ("id", "b")):
            data = workload()
            data["frames"][0]["steps"][0]["cores"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                score.check_load(data, intervals(1), 60)
        for field in ("dropped_steps", "hidden_fragments", "dropped_inputs"):
            data = workload()
            data[field] = 1
            with self.assertRaisesRegex(ValueError, field):
                score.check_load(data, intervals(1), 60)

    def test_duplicate_npc_core_or_missing_force(self):
        for field, value in (("npc", "a"), ("npc", "npc1"), ("npc", "npc49"),
                             ("full_body", 1), ("impulse_ns", 0), ("impact_step", 2)):
            data = workload()
            data["frames"][0]["steps"][0]["reactions"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                score.check_load(data, intervals(1), 60)

    def test_zero_steps_multiple_steps_and_actual_tear(self):
        data = workload()
        frame = data["frames"][0]
        first, = frame["steps"]
        next_tick = dict(first, step=2, new_tears=1)
        data["frames"] += [dict(frame, frame=2, steps=[]),
                           dict(frame, frame=3, due_step=3, steps=[next_tick, dict(next_tick, step=3)])]
        load = score.check_load(data, intervals(3), 60)
        self.assertEqual(load.tears, {2})
        self.assertEqual((load.overlap_steps, load.reactions), (3, {0, 2}))

    def test_clock_cannot_freeze(self):
        data = workload()
        data["frames"].append(dict(data["frames"][0], frame=2, steps=[]))
        with self.assertRaisesRegex(ValueError, "clock"):
            score.check_load(data, intervals(2, 20), 60)


class EquipmentTests(unittest.TestCase):
    def setUp(self):
        self.data = workload()
        self.data["scenario"] = "cold"
        self.data["swaps"] = [
            dict(actor=who, request_step=2, effect_step=3, collision_step=3,
                 request_us=12000, ready_us=18000, effect_us=21000 + i * 1000,
                 visible_us=29000, retired_us=30000, old_layers=["inner", "outer"],
                 new_layers=["jacket", "lining"], exclusive=["cloth", "mesh"], prepared=[])
            for i, who in enumerate(self.data["cores"])]
        actors = self.data["frames"][0]["steps"][0]["cores"]
        self.steps = {step: (step - 1, {c: set(self.data["swaps"][0][kind]) for c in self.data["cores"]},
                             actors) for step, kind in enumerate(("old_layers", "old_layers", "new_layers"), 1)}

    def validate(self):
        return score.check_swaps(self.data, [0, 10000, 20000, 30000], self.steps)

    def test_separate_waits_and_cache_conditions(self):
        report, _ = self.validate()
        self.assertEqual(report["actors"]["a"]["wait_ms"], 9)
        self.assertEqual(report["slower_ms"], 10)
        for swap in self.data["swaps"]:
            swap.update(prepared=swap["exclusive"], ready_us=1000)
        with self.assertRaisesRegex(ValueError, "cold"):
            self.validate()
        self.data["scenario"] = "preloaded"
        self.assertEqual(report["slower_ms"], self.validate()[0]["slower_ms"])
        self.data["swaps"][1]["prepared"] = ["mesh"]
        with self.assertRaisesRegex(ValueError, "preload"):
            self.validate()

    def test_missing_or_unfinished_second_actor(self):
        for field, value in (("actor", "a"), ("request_step", 3), ("effect_step", 4),
                             ("collision_step", 2), ("request_us", 1), ("visible_us", 30001), ("retired_us", 30001),
                             ("new_layers", ["inner", "outer"])):
            swap = self.data["swaps"][1]
            original = swap[field]
            swap[field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                self.validate()
            swap[field] = original
        self.data["swaps"].pop()
        with self.assertRaises(ValueError):
            self.validate()


class CutTests(unittest.TestCase):
    def setUp(self):
        self.boundaries = [0, 10000, 20000, 30000]
        hit = dict(layer="outer", cut_us=12000, collision_us=13000, visible_us=29000,
                   before=0, revision=1, collision_revision=1, new_segments=12)
        self.attack = dict(id="swing", actor="a", target="b", input_us=1000,
                           layers=["outer", "inner"], hits=[hit, dict(hit, layer="inner", collision_us=21000)])
        self.data = dict(cores=["a", "b"], attacks=[self.attack])

    def test_swings_not_segments_layers_frames_or_misses(self):
        frames, committed, _ = score.check_attacks(self.data, self.boundaries)
        self.assertEqual((frames, committed), ({1}, [21000]))
        self.data["attacks"].extend([dict(self.attack, id="other", actor="b", target="a"),
                                     dict(self.attack, id="miss", hits=[])])
        frames, committed, _ = score.check_attacks(self.data, self.boundaries)
        self.assertEqual((frames, len(committed)), ({1}, 2))

    def test_uncommitted_or_replayed_cuts(self):
        for field, value in (("new_segments", 0), ("revision", 0), ("collision_revision", 0),
                             ("collision_us", 1), ("visible_us", 30001), ("cut_us", 999)):
            bad = deepcopy(self.data)
            bad["attacks"][0]["hits"][0][field] = value
            with self.subTest(field=field), self.assertRaises(ValueError):
                score.check_attacks(bad, self.boundaries)
        for extra in (self.attack, dict(self.attack, id="reuse")):
            with self.assertRaises(ValueError):
                score.check_attacks(dict(self.data, attacks=[self.attack, extra]), self.boundaries)
        self.attack["hits"].pop()
        with self.assertRaisesRegex(ValueError, "partial"):
            score.check_attacks(self.data, self.boundaries)
        self.attack["hits"].clear()
        with self.assertRaisesRegex(ValueError, "no effective"):
            score.check_attacks(self.data, self.boundaries)


class RecoveryTests(unittest.TestCase):
    def setUp(self):
        # Boundary arithmetic in integer microseconds. Only the final full second is stable.
        self.rows = intervals(215)
        self.boundaries = [i * 10000 for i in range(len(self.rows) + 1)]
        self.inputs = [dict(input_us=i * 100000 or 1) for i in range(10)]
        self.commits = [item["input_us"] + 1000 for item in self.inputs]
        self.ready = [False] * 114 + [True] * 101

    def check(self):
        return score.check_burst(self.rows, self.boundaries, self.ready, self.inputs, self.commits, 0)

    def test_exactly_250ms_and_full_second(self):
        self.assertEqual(self.check()["recovery_ms"], 250)
        self.boundaries.pop()
        self.rows.pop()
        with self.assertRaisesRegex(ValueError, "stable second"):
            self.check()

    def test_first_planned_second_cannot_slide_or_borrow_recovery(self):
        self.commits[-1] = 1000000
        with self.assertRaisesRegex(ValueError, "9 in-window"):
            self.check()
        self.commits[-1] = 999999
        self.assertEqual(self.check()["cuts_in_second"], 10)

    def test_delay_backlog_peak_and_confirmation(self):
        self.inputs[-1]["input_us"] -= 1
        with self.assertRaisesRegex(ValueError, "250 ms"):
            self.check()
        self.inputs[-1]["input_us"] += 1
        self.ready[114] = False
        with self.assertRaisesRegex(ValueError, "250 ms"):
            self.check()
        self.ready[114] = True
        self.rows[0] = score.Frame(1, 0, 10, 33.331)
        self.assertFalse(self.check()["passed"])
        self.rows[-1] = score.Frame(215, 2140, 10, 34)
        with self.assertRaisesRegex(ValueError, "stable second"):
            self.check()


if __name__ == "__main__":
    unittest.main()
