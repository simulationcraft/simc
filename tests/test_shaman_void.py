"""Regression tests for the Elemental Shaman Midnight season 3 set."""

import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
BINARY = Path(os.environ.get(
    "SIMC_BINARY", ROOT / ("simc.exe" if os.name == "nt" else "simc")
))
PROFILE = ROOT / "profiles" / "MID2" / "MID2_Shaman_Elemental.simc"
PLAYER = "Player 'MID2_Shaman_Elemental_Farseer'"
LAVA = "performs Action 'lava_burst' (51505)"
ASCENDANCE_LAVA = "performs Action 'lava_burst_asc' (51505)"
METEOR = "performs Action 'void_meteor' (1326752)"
VOID_GAIN = "gains Buff 'elemental_void'"
SURGE_GAIN = "gains Buff 'void_surge'"
SURGE_SPEND = ("decrements Buff 'void_surge'", "loses Buff 'void_surge'")
SWIFTNESS_GAIN = "gains Buff 'ancestral_swiftness'"


def simulate(*args):
    with tempfile.TemporaryDirectory() as directory:
        output = Path(directory) / "simulation.log"
        subprocess.run(
            [
                str(BINARY), "ptr=1", str(PROFILE),
                "iterations=1", "threads=1", "debug=1", f"output={output}",
                *args,
            ],
            cwd=ROOT, check=True, capture_output=True, text=True,
        )
        return output.read_text(encoding="utf-8").splitlines()


def events_by_time(lines):
    groups = {}
    for line in lines:
        if PLAYER not in line:
            continue
        timestamp = line.split(" ", 1)[0]
        if re.fullmatch(r"\d+\.\d+", timestamp):
            groups.setdefault(timestamp, []).append(line)
    return list(groups.values())


def contains(lines, text):
    return any(text in line for line in lines)


class ShamanVoidTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sets = (
            "set_bonus=midnight_season_2_2pc=0/midnight_season_2_4pc=0/"
            "midnight_season_3_2pc=1/midnight_season_3_4pc=1"
        )
        cls.single = simulate(sets, "seed=1")
        cls.ascendance = simulate(
            sets, "seed=3", "desired_targets=5", "max_time=90",
            "actions=flame_shock,if=!dot.flame_shock.ticking/"
            "ascendance,if=buff.void_surge.up/lava_burst/lightning_bolt",
        )
        cls.swiftness = simulate(
            sets, "seed=1", "max_time=90",
            "actions=flame_shock,if=!dot.flame_shock.ticking/"
            "ancestral_swiftness,if=buff.void_surge.up/lava_burst/lightning_bolt",
        )
        cls.ascendance_swiftness = simulate(
            sets, "seed=3", "desired_targets=5", "max_time=90",
            "actions=flame_shock,if=!dot.flame_shock.ticking/"
            "ancestral_swiftness,if=buff.void_surge.up/"
            "ascendance,if=buff.void_surge.up/lava_burst/lightning_bolt",
        )
        cls.two_piece = simulate(
            sets.replace("midnight_season_3_4pc=1", "midnight_season_3_4pc=0"),
            "seed=1",
        )

    def test_meteor_coefficients(self):
        amounts = [
            float(match.group(1))
            for line in self.ascendance
            if "direct amount for Action 'void_meteor'" in line
            for match in [re.search(r"s_mod=([\d.]+)", line)]
            if match
        ]
        self.assertGreaterEqual(len(amounts), 5)
        self.assertEqual(amounts[:5], [4.8, 3.6, 3.6, 3.6, 3.6])

    def test_ascendance_meteors_and_stacks_do_not_consume_surge(self):
        groups = events_by_time(self.ascendance)
        group = next(
            group for group in groups
            if contains(group, ASCENDANCE_LAVA) and contains(group, VOID_GAIN)
        )
        self.assertEqual(sum(METEOR in line for line in group), 5)
        self.assertEqual(sum(VOID_GAIN in line for line in group), 5)
        self.assertFalse(any(contains(group, event) for event in SURGE_SPEND))
        self.assertLess(
            next(i for i, line in enumerate(group) if VOID_GAIN in line),
            next(i for i, line in enumerate(group) if ASCENDANCE_LAVA in line),
        )

    def test_swiftness_preserves_surge_for_normal_lava_burst(self):
        group = next(
            group for group in events_by_time(self.swiftness)
            if contains(group, SWIFTNESS_GAIN) and contains(group, LAVA)
        )
        self.assertFalse(contains(group, METEOR))
        self.assertFalse(contains(group, VOID_GAIN))
        self.assertFalse(any(contains(group, event) for event in SURGE_SPEND))

    def test_swiftness_prevents_ascendance_meteors(self):
        group = next(
            group for group in events_by_time(self.ascendance_swiftness)
            if contains(group, SWIFTNESS_GAIN) and contains(group, ASCENDANCE_LAVA)
        )
        self.assertFalse(contains(group, METEOR))
        self.assertFalse(contains(group, VOID_GAIN))
        self.assertFalse(any(contains(group, event) for event in SURGE_SPEND))

    def test_surge_gained_during_cast_does_not_trigger_meteor(self):
        start = None
        for i, line in enumerate(self.single):
            if PLAYER not in line:
                continue
            if "schedules execute for Action 'lava_burst' (51505)" in line:
                start = i
            elif start is not None and LAVA in line:
                if contains(self.single[start:i], SURGE_GAIN):
                    timestamp = line.split(" ", 1)[0]
                    group = next(
                        group for group in events_by_time(self.single)
                        if group[0].startswith(timestamp + " ")
                    )
                    self.assertFalse(contains(group, METEOR))
                    self.assertFalse(contains(group, VOID_GAIN))
                    self.assertFalse(any(contains(group, event) for event in SURGE_SPEND))
                    return
                start = None
        self.fail("No Lava Burst gained Void Surge during its cast")

    def test_surge_meteor_grants_stack_before_lava_burst(self):
        group = next(
            group for group in events_by_time(self.single)
            if contains(group, LAVA) and contains(group, METEOR)
            and any(contains(group, event) for event in SURGE_SPEND)
        )
        self.assertLess(
            next(i for i, line in enumerate(group) if VOID_GAIN in line),
            next(i for i, line in enumerate(group) if LAVA in line),
        )

    def test_stormkeeper_stack_precedes_triggering_spell(self):
        lightning = "performs Action 'lightning_bolt' (188196)"
        group = next(
            group for group in events_by_time(self.single)
            if contains(group, lightning) and contains(group, METEOR)
        )
        self.assertLess(
            next(i for i, line in enumerate(group) if VOID_GAIN in line),
            next(i for i, line in enumerate(group) if lightning in line),
        )

    def test_two_piece_meteors_do_not_grant_four_piece_buff(self):
        self.assertTrue(contains(self.two_piece, METEOR))
        self.assertFalse(contains(self.two_piece, VOID_GAIN))


if __name__ == "__main__":
    unittest.main()
