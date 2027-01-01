"""Tests of the trainer's building blocks. They need no simc and take a few seconds: python test_trainer.py

They cover the parts where a mistake would not cause an error but only worse training.
"""

import math
import os
import tempfile
import unittest

import numpy as np
import torch
import torch.nn as nn

import make_template
import networks
import ppo_common
import scarce
import trend


def make_fights(rng, n=200, mean_length=300.0, step=1.5):
    """Decision times of fights with varying length: (time, duration, length, fight, last)."""
    parts = []
    for fight in range(n):
        length = mean_length * rng.uniform(0.8, 1.2)
        time = np.cumsum(np.append(0.0, rng.uniform(0.8, 1.2, int(2 * length / step)) * step))
        time = time[time < length]
        last = np.zeros(len(time), bool)
        last[-1] = True
        parts.append((time, np.diff(np.append(time, length)), np.full(len(time), length), np.full(len(time), fight), last))
    return [np.concatenate(p) for p in zip(*parts)]


class Advantages(unittest.TestCase):
    def test_gae_matches_its_definition(self):
        rng = np.random.default_rng(1)
        time, _, _, fight, last = make_fights(rng, n=3, mean_length=40)
        reward, value, tau = rng.normal(size=len(time)), rng.normal(size=len(time)), 7.0
        result = networks.gae(reward, value, time, last, tau)
        for i in range(len(time)):
            expected = 0.0
            for j in range(i, len(time)):
                if fight[j] != fight[i]:
                    break
                following = 0.0 if last[j] else value[j + 1]
                expected += math.exp(-(time[j] - time[i]) / tau) * (reward[j] + following - value[j])
            self.assertAlmostEqual(result[i], expected, places=9)

    def test_returns_to_go(self):
        last = np.array([False, False, True, False, True])
        np.testing.assert_allclose(networks.returns_to_go(np.array([1.0, 2, 3, 4, 5]), last), [6, 5, 3, 9, 5])


class Trend(unittest.TestCase):
    def setUp(self):
        self.rng = np.random.default_rng(2)

    def learn(self, rate, indicators=(), raw=None, batches=3):
        """Trains a trend on fights whose true damage rate is rate(time, length)."""
        fitted = None
        for _ in range(batches):
            time, duration, length, _, last = make_fights(self.rng)
            inputs = raw(time, length) if raw else np.zeros((len(time), 1))
            damage = rate(time + duration / 2, length) * duration * self.rng.gamma(4, 0.25, len(time))
            damage /= damage.sum() / duration.sum()
            fitted = fitted or trend.Trend(length.max() * 1.05, indicators)
            active = fitted.active_seconds(inputs, duration, last)
            fitted.update(time, duration, length, active, damage)
        return fitted, (time, duration, length, active), damage

    def test_flat_damage_gives_a_flat_trend(self):
        fitted, interval, _ = self.learn(lambda t, length: np.ones(len(t)))
        self.assertEqual(fitted.describe(), "flat")
        np.testing.assert_allclose(fitted.expected(*interval), interval[1], atol=0.05)

    def test_finds_an_execute_phase(self):
        fitted, (time, duration, length, active), damage = self.learn(lambda t, length: np.where(t > 0.8 * length, 4.0, 1.0))
        self.assertEqual(len(fitted.steps), 1, fitted.steps)
        self.assertIn("80.", fitted.steps[0])
        expected = fitted.expected(time, duration, length, active)
        late = time > 0.82 * length
        ratio = (expected[late].sum() / duration[late].sum()) / (expected[~late].sum() / duration[~late].sum())
        self.assertAlmostEqual(ratio, 4.0, delta=0.4)
        self.assertAlmostEqual(expected.sum() / damage.sum(), 1.0, delta=0.02)

    def test_finds_an_external_input(self):
        def raw(time, length):
            return ((time + 7.3 * length) % 60 < 10).astype(np.float32)[:, None]  # a different schedule in every fight
        fitted, _, _ = self.learn(lambda t, length: np.where((t + 7.3 * length) % 60 < 10, 3.0, 1.0), [(0, 0.5, "burst")], raw)
        self.assertTrue(any(s.startswith("burst") for s in fitted.steps), fitted.steps)
        self.assertGreater(fitted.indicator_rate[0], 1.0)

    def test_ignores_short_peaks(self):
        fitted, _, _ = self.learn(lambda t, length: np.where(t < 10, 4.0, 1.0))
        self.assertEqual(fitted.describe(), "flat")


class ExternalInputs(unittest.TestCase):
    def test_tells_external_from_influenced(self):
        rng = np.random.default_rng(3)
        time, _, length, fight, last = make_fights(rng, n=400)
        action = rng.integers(0, 3, len(time))
        past = networks.action_history(action, time, last, 3)
        event = ((time + 7.3 * length) % 60 < 10).astype(np.float32)   # depends on the fight, not on the actions
        buff = (past[:, 0] + rng.normal(0, 0.5, len(time))).astype(np.float32)  # caused by action 0
        raw = np.stack([event, buff, time.astype(np.float32), np.ones(len(time), np.float32)], axis=1)
        external, _ = trend.external_inputs(raw, past, time, length, fight)
        self.assertEqual(external.tolist(), [True, False, False, False])


class ScarceActions(unittest.TestCase):
    def test_finds_cooldowns_but_not_procs(self):
        rng = np.random.default_rng(4)
        time, _, length, _, last = make_fights(rng, n=100, mean_length=600)
        n = len(time)
        usable = np.ones((n, 3), bool)
        usable[:, 2] = rng.random(n) < 0.01  # a rare proc
        action = np.zeros(n, np.int64)
        ready = 0.0
        for i in range(n):
            if i == 0 or last[i - 1]:
                ready = 0.0
            usable[i, 1] = time[i] >= ready  # a cooldown of 120 s, used when ready
            if usable[i, 2]:
                action[i] = 2
            elif usable[i, 1]:
                action[i], ready = 1, time[i] + 120
        found = scarce.find_scarce(action, usable, time, length, last, ["filler", "cooldown", "proc"], 90.0)
        self.assertEqual(list(found), [1])
        self.assertAlmostEqual(found[1], 120, delta=3)
        self.assertFalse(scarce.find_scarce(action, usable, time, length, last, ["filler", "auto_shot", "proc"], 90.0))

    def test_factors_are_probabilities(self):
        torch.manual_seed(5)
        legal = torch.rand(500, 6) < 0.6
        legal[:, 0] = True
        log_probs = torch.randn(500, 6).double().masked_fill(~legal, networks.ILLEGAL).log_softmax(-1)
        every = torch.arange(500)
        total = torch.zeros(500, dtype=torch.double)
        for a in range(6):  # over all actions, first * second has to add up to 1, and to pi(a) for each
            action = torch.full((500,), a)
            split = scarce.ScarceSplit([2, 4], legal, action)
            first, second = split.factors(log_probs, log_probs[:, a], every)
            torch.testing.assert_close(first + second, log_probs[:, a])
            no_choice = ~legal[:, [2, 4]].any(1)
            self.assertTrue((first[no_choice] == 0).all())
            if a in (2, 4):
                self.assertTrue((second[legal[:, a]].abs() < 1e-9).all())
            total += torch.where(legal[:, a], (first + second).exp(), 0.0)
        torch.testing.assert_close(total, torch.ones(500, dtype=torch.double))

    def test_share_of_opportunities_taken(self):
        legal = torch.ones(200, 3, dtype=torch.bool)
        legal[100:, 2] = False  # no opportunity
        action = torch.cat([torch.full((75,), 2), torch.zeros(125, dtype=torch.int64)])
        self.assertAlmostEqual(scarce.ScarceSplit([2], legal, action).share_taken(), 0.75)
        self.assertIsNone(scarce.ScarceSplit([2], legal[50:], action[50:]).share_taken())

    def test_horizon_and_opportunities_end_without_restriction(self):
        s = scarce.ScarceActions({1: 300.0}, 300.0, 1.2, 0.33)
        self.assertAlmostEqual(s.advantage_seconds(0.0, 10.0), 300.0)
        self.assertAlmostEqual(s.advantage_seconds(1.0, 10.0), 10.0)
        line = s.restrict(["a", "potion"], 1.0, np.random.default_rng(0))[1]
        self.assertTrue(line.endswith("<1.00000"), line)


class Entropy(unittest.TestCase):
    def test_kinds_of_waiting_count_as_one_action(self):
        legal = torch.tensor([[True, True, True], [False, True, True], [True, True, False]])
        logits = torch.log(torch.tensor([[0.5, 0.2, 0.3], [0.1, 0.5, 0.5], [0.5, 0.5, 0.1]]))
        log_probs = logits.masked_fill(~legal, networks.ILLEGAL).log_softmax(-1).requires_grad_()
        merged = networks.decision_entropy(log_probs, torch.tensor([False, True, True]))
        torch.testing.assert_close(merged.detach(), torch.tensor([math.log(2), 0.0, math.log(2)]))
        merged.sum().backward()
        self.assertTrue(log_probs.grad.isfinite().all())
        one_kind = networks.decision_entropy(log_probs.detach(), torch.tensor([False, False, True]))
        self.assertAlmostEqual(float(one_kind[1]), math.log(2), places=6)


class PolicyFiles(unittest.TestCase):
    def test_add_condition(self):
        self.assertEqual(ppo_common.add_condition("potion", "x<1"), "potion,if=x<1")
        self.assertEqual(ppo_common.add_condition("use_item,slot=trinket1,if=a|b,line_cd=5", "x<1"),
                         "use_item,slot=trinket1,if=(a|b)&(x<1),line_cd=5")

    def test_header_round_trip_and_errors(self):
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "policy.txt")
            net = networks.make_mlp(2, [3], 2, nn.ReLU)
            ppo_common.write_policy(path, ["a", "(b>1)"], [0, 1], [1, 2], ["x,if=y", "z"], networks.policy_layers(net))
            self.assertEqual(ppo_common.read_policy_header(path), (["a", "(b>1)"], ["x,if=y", "z"]))
            for text in ("version 2\n", "version 1\ninputs 2\na 0 1\nactions 1\nx\n", "version 1\ninputs 1\na 0 1\nactions 1\nx\ny\n"):
                with open(path, "w") as f:
                    f.write(text)
                with self.assertRaises(ppo_common.TrainingError):
                    ppo_common.read_policy_header(path)


class Templates(unittest.TestCase):
    def build(self, *lines):
        return make_template.build("\n".join(lines + ("action a", "action b")))

    def test_inputs(self):
        inputs, actions = self.build("buff x stacks=2 react  # a proc", "cooldown y charges=2", "resource rage step=40 max=100",
                                     "prev_gcd p q", "", "# comment", "input time", "input fight_remains")
        new = [i for i in inputs if i not in make_template.BASELINE]
        self.assertEqual(new, [
            "buff.x.react", "(buff.x.react>=1)", "(buff.x.react>=2)", "buff.x.react_remains",
            "(((buff.x.react_remains%gcd.max)>?8)%8)",
            "cooldown.y.charges_fractional", "(cooldown.y.charges>=1)", "(cooldown.y.charges>=2)", "cooldown.y.recharge_time",
            "(((cooldown.y.recharge_time%gcd.max)>?8)%8)",
            "rage", "(rage>=40)", "(rage>=80)", "prev_gcd.1.p", "prev_gcd.1.q", "time"])
        self.assertEqual(actions, ["a", "b"])
        self.assertEqual(len(inputs), len(set(inputs)))

    def test_result_is_a_valid_template(self):
        inputs, actions = self.build("buff x")
        with tempfile.TemporaryDirectory() as directory:
            path = os.path.join(directory, "template.txt")
            with open(path, "w") as f:
                f.write(make_template.template_text(inputs, actions))
            self.assertEqual(ppo_common.read_policy_header(path), (inputs, actions))

    def test_mistakes(self):
        for line in ("buf x", "buff", "buff x stack=3", "buff x stacks=many", "resource rage step=10", "input a b",
                     "action nothing", "action c,use_while_casting=1"):
            with self.assertRaises(make_template.TemplateError, msg=line):
                self.build(line)


class InputScaling(unittest.TestCase):
    def test_outputs_do_not_change(self):
        torch.manual_seed(6)
        net = networks.make_mlp(5, [16], 2, nn.ReLU).double()
        optimizer = torch.optim.Adam(net.parameters())
        net(torch.randn(8, 5).double()).sum().backward()
        optimizer.step()
        raw, extra = torch.randn(50, 3).double() * 4, torch.randn(50, 2).double()
        old = np.array([0.5, 0, 1]), np.array([1.0, 2, 3])
        new = np.array([1.5, 0, -1]), np.array([4.0, 2, 5])
        scaled = lambda o, s: torch.cat([(raw - torch.tensor(o)) / torch.tensor(s), extra], dim=1)
        before = net(scaled(*old))
        networks.change_input_scaling(net, optimizer, *old, *new)
        torch.testing.assert_close(net(scaled(*new)), before)

    def test_ranges(self):
        low, high = ppo_common.input_ranges(np.array([[1, 5, 1e6], [3, 5, 2], [2, 5, 4]], np.float32))
        np.testing.assert_allclose(low, [1, 0, 2])
        np.testing.assert_allclose(high, [3, 5, 4])


if __name__ == "__main__":
    unittest.main()
