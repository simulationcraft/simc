#!/usr/bin/env python3
"""Trains a policy that chooses an actor's actions, using PPO with simc as the environment.

    python train_ppo.py --profile my_actor.simc --template my_template.txt

The result is runs/my_actor/policy_final.txt. Run the same command again to continue an interrupted run. README.md
describes the template, the options and how to use the result.

Each round: export the policy, let simc play fights with it and record every decision, update the policy. A second
network, the critic, predicts the damage still to come and is used to judge the actions; it is never exported.

Where to find things:
    train_ppo.py        command line, training loop, PPO update (this file)
    networks.py         networks, the critic's extra inputs, advantage estimation
    trend.py            expected damage rate over a fight, subtracted from the rewards
    scarce.py           learning when to use actions with long cooldowns
    ppo_common.py       policy files, running simc, input ranges
    read_trajectory.py  reader for the decisions recorded by simc

The trainer never looks inside the profile. Everything it needs is measured in recorded fights.
"""

import argparse
import csv
import hashlib
import json
import math
import os
import secrets
import shutil
import sys
import time
from dataclasses import dataclass

try:
    import numpy as np
    import torch
    import torch.nn as nn
    from networks import decision_entropy, gae, in_chunks, make_mlp, masked_log_probs  # needs Numba
except ImportError as e:
    sys.exit(f"{e}. The trainer needs NumPy, PyTorch and Numba: pip install numpy torch numba")

import networks
import scarce
import trend as trend_module
from ppo_common import (Simc, TrainingError, find_simc, input_ranges, read_policy_header, write_policy)
from read_trajectory import read_trajectory

# ---------------------------------------------------------------------------
# Settings that rarely need changing. Times are in seconds of fight time.
# ---------------------------------------------------------------------------

REWARD_UNIT = 1.5            # rewards are measured in units of the average damage done in this time
NORM_LIMIT = 10.0            # simc clips normalized inputs to +-10 (NORM_LIMIT in nn_policy.hpp)
POLICY_GRAD_NORM = 0.5       # gradient clipping
CRITIC_GRAD_NORM = 1.0
CLIP = 0.2                   # PPO clipping range
MAX_KL = 0.03                # stop a round's policy epochs when the policy has changed by this much
CRITIC_LR = (1e-3, 2e-4)     # at the start and end of training
CRITIC_WARMUP = 20           # extra critic epochs in the first round
AVERAGING = 0.9              # the exported policy is a running average of the weights with this decay per round
PROBE_BATCHES = 5            # size of the probe, in first-round batches
WIDEN = 1.5                  # widen an input's range when a value is this many times further out than seen before
SCARCE_LOCKOUT = 90.0        # an action is scarce if using it locks it for at least this long ...
SCARCE_FIGHT_PART = 0.8      # ... or for at least this part of an average fight, if that is shorter
SCARCE_WAIT = 0.33           # first mean wait for an opportunity, relative to the lockout
SCARCE_UNTIL = 0.6           # opportunities are unrestricted from this point of training
SCARCE_ALWAYS = 0.9          # if the policy takes this share of all opportunities, saving the action is pointless ...
SCARCE_PILOT = (0.1, 0.33)   # ... and if that is the case between these points, training starts over without
                             # restrictions. Earlier, the policy may not have learned yet that saving pays off
MAX_PARITY = 1e-2            # largest acceptable difference between simc's and our log probabilities
CHECKPOINT_SECONDS = 60      # wall-clock time between checkpoints

LOG_COLUMNS = ["round", "progress", "seconds", "fights", "decisions", "dps", "dps_se", "entropy", "kl", "epochs",
               "opportunities_taken", "critic_score", "advantage_std", "parity", "t_sim", "t_update", "eval_dps", "eval_se", "eval_gain"]


def schedule(spec, progress):
    """Value of 'a' (constant) or 'a:b' (geometric) at progress 0..1."""
    values = [float(x) for x in spec.split(":")]
    return values[0] * (values[-1] / values[0]) ** progress


def sizes(spec):
    return [int(n) for n in spec.split(",") if n]


def schedule_option(text):
    parts = text.split(":")
    if len(parts) > 2 or not all(0 < float(x) < math.inf for x in parts):
        raise ValueError
    return text


def sizes_option(text):
    if not all(n > 0 for n in sizes(text)):
        raise ValueError
    return text


def positive_number(text):
    if not 0 < float(text) < math.inf:
        raise ValueError
    return float(text)


def positive_int(text):
    if int(text) < 1:
        raise ValueError
    return int(text)


def parse_args():
    p = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.ArgumentDefaultsHelpFormatter)
    p.add_argument("--profile", required=True, help="the actor's .simc profile")
    p.add_argument("--template", required=True, help="policy file with the inputs and actions sections")
    p.add_argument("--simc", default=None, help="simc command; options that must come before the profile can follow "
                   "the path (default: look in the current directory, this source tree and the PATH)")
    p.add_argument("--workdir", default=None, help="output directory (default: runs/<profile name>)")
    p.add_argument("--simc-arg", action="append", default=[], metavar="ARG",
                   help="extra simc option placed after the profile, such as max_time=180; repeatable")

    g = p.add_argument_group("length of the training")
    g.add_argument("--decisions", type=positive_number, default=40e6, help="total number of decisions to learn from; "
                   "a typical actor makes 200 to 300 in a 5-minute fight")
    g.add_argument("--minutes", type=positive_number, default=None, help="train for this long instead")
    g.add_argument("--batch", type=schedule_option, default="50000:1000000",
                   help="decisions per round, in the first and last round")

    g = p.add_argument_group("hardware")
    g.add_argument("--threads", type=int, default=0, help="threads for simc; 0: all")
    g.add_argument("--update-threads", type=int, default=0, help="PyTorch threads for the updates; 0: choose. Many "
                   "threads do not help small networks, and are very slow when other programs need the CPU")
    g.add_argument("--device", default="cpu", help="PyTorch device for the updates: cpu, cuda, cuda:1, ...")

    g = p.add_argument_group("learning (a:b changes geometrically from a to b during the training)")
    g.add_argument("--hidden", type=sizes_option, default="64,64", help="hidden layers of the policy network")
    g.add_argument("--critic-hidden", type=sizes_option, default="128,128", help="hidden layers of the critic")
    g.add_argument("--lr", type=schedule_option, default="3e-3:1e-4", help="learning rate of the policy")
    g.add_argument("--entropy", type=schedule_option, default="0.1:0.001", help="bonus for keeping the policy random")
    g.add_argument("--tau", type=schedule_option, default="10", help="how far ahead an action is judged by what really "
                   "happened, in seconds of fight time; the critic's prediction covers the rest")
    g.add_argument("--critic-tau", type=schedule_option, default="30", help="the same for the critic's own training targets")
    g.add_argument("--epochs", type=positive_int, default=4, help="passes over each batch")
    g.add_argument("--minibatch", type=positive_int, default=4096, help="decisions per gradient step")
    g.add_argument("--no-scarce", action="store_true", help="no special treatment of actions with long cooldowns")
    g.add_argument("--seed", type=int, default=None, help="random seed (default: a new one for every new run)")

    g = p.add_argument_group("output")
    g.add_argument("--eval-every", type=positive_int, default=10, help="rounds between evaluations")
    g.add_argument("--eval-hours", type=float, default=150, help="fight time per evaluation in hours; "
                   "the final one uses ten times as much")
    g.add_argument("--keep-trajectories", action="store_true", help="keep every round's recorded decisions")
    return p.parse_args()


# ---------------------------------------------------------------------------
# Recorded fights
# ---------------------------------------------------------------------------

@dataclass
class Batch:
    """One round's decisions, in order, fight after fight. Every array has one entry per decision."""
    raw: np.ndarray        # input values as seen by simc
    legal: np.ndarray      # which actions were usable
    action: np.ndarray     # the chosen action
    log_prob: np.ndarray   # its log probability according to simc
    damage: np.ndarray     # damage until the next decision
    time: np.ndarray       # seconds since the pull
    duration: np.ndarray   # seconds until the next decision, or until the end of the fight
    length: np.ndarray     # length of the fight
    fight: np.ndarray      # number of the fight
    last: np.ndarray       # is this the last decision of its fight?

    @classmethod
    def read(cls, path, expressions, actions):
        t = read_trajectory(path)
        if [e for e, _, _ in t.inputs] != expressions or t.actions != actions:
            raise TrainingError("simc recorded other inputs or actions than requested")
        if t.episodes < 2:
            raise TrainingError("simc recorded fewer than two fights")
        remaining = t.features[:, expressions.index("fight_remains")]
        length = t.time + remaining
        # Everything that depends on the length of a fight relies on fight_remains being exact.
        drift = np.abs(length - length[t.terminal][t.episode]).max()
        if remaining.min() < -0.01 or drift > 0.1:
            raise TrainingError(
                f"fight_remains is not the exact remaining time (smallest value: {remaining.min():.1f} s, change of the "
                f"implied fight length during a fight: up to {drift:.1f} s). The trainer needs fights of a predetermined "
                "length, which is simc's default. Does the profile set fixed_time=0, or use a fight style that does?")
        duration = np.append(t.time[1:], 0.0) - t.time
        duration[t.terminal] = remaining[t.terminal]
        return cls(raw=t.features, legal=t.mask, action=t.action, log_prob=t.log_prob, damage=t.reward, time=t.time,
                   duration=duration, length=length.astype(np.float64), fight=t.episode.astype(np.int64), last=t.terminal)

    def __len__(self):
        return len(self.action)

    @property
    def fights(self):
        return int(self.fight[-1]) + 1

    def damage_rate(self):
        """Average damage per second over all fights."""
        return self.damage.sum() / self.duration.sum()

    def dps(self):
        """Mean DPS and its standard error, every fight counting equally, as simc reports it."""
        per_fight = np.bincount(self.fight, self.damage) / self.length[self.last]
        return per_fight.mean(), per_fight.std(ddof=1) / math.sqrt(len(per_fight))


# ---------------------------------------------------------------------------
# Trainer
# ---------------------------------------------------------------------------

class Trainer:
    def __init__(self, args):
        self.args = args
        self.workdir = args.workdir or os.path.join("runs", os.path.splitext(os.path.basename(args.profile))[0])
        for path in (args.profile, args.template):
            if not os.path.isfile(path):
                raise TrainingError(f"{path} does not exist")
        self.expressions, self.actions = read_policy_header(args.template)
        if "fight_remains" not in self.expressions:
            raise TrainingError(f"{args.template}: the inputs must include fight_remains, which the trainer needs to know "
                                "how long a fight lasts. Add the line 'fight_remains 0 1' and increase the count.")
        if len(self.actions) < 2:
            raise TrainingError(f"{args.template}: there is nothing to learn with fewer than two actions")
        self.names = [a.split(",")[0] for a in self.actions]
        self.device = torch.device(args.device)
        if self.device.type == "cuda" and not torch.cuda.is_available():
            raise TrainingError("--device cuda: this PyTorch installation has no usable GPU")
        torch.set_num_threads(args.update_threads or min(4, os.cpu_count() or 1))
        os.makedirs(self.workdir, exist_ok=True)
        command = args.simc or find_simc()
        if not command:
            raise TrainingError("simc not found. Pass its location with --simc.")
        self.simc = Simc(command, args.profile, args.simc_arg + ([f"threads={args.threads}"] if args.threads else []),
                         self.path("simc.log"))
        self.trajectory_dir = self._trajectory_dir()

        # An unfinished run in the work directory is continued.
        saved = self.read_checkpoint()
        if saved:
            self.seed = saved["seed"]
            if args.seed not in (None, self.seed):
                raise TrainingError(f"{self.workdir} contains a run with --seed {self.seed}")
        else:
            self.seed = args.seed if args.seed is not None else secrets.randbelow(2 ** 31)
        torch.manual_seed(self.seed)

        self.create_networks()
        self.round = 0           # completed rounds
        self.decisions = 0       # decisions learned from so far
        self.seconds = 0.0       # training time so far, without evaluations
        self.pilot = (0, 0, 0.0)  # rounds, decisions and seconds before training started over, see start_over()
        self.offset, self.scale = np.zeros(len(self.expressions)), np.ones(len(self.expressions))
        self.max_time = self.mean_length = self.decisions_per_fight = 0.0
        self.trend = self.scarce = None
        self.baseline = None     # (DPS, standard error) of the profile's own action list
        self.last_checkpoint = time.time()
        if saved:
            self.restore(saved)

    def create_networks(self):
        n, m = len(self.expressions), len(self.actions)
        self.policy = make_mlp(n, sizes(self.args.hidden), m, nn.ReLU).to(self.device)
        self.average = make_mlp(n, sizes(self.args.hidden), m, nn.ReLU).to(self.device)
        self.average.load_state_dict(self.policy.state_dict())
        self.critic = make_mlp(n + networks.n_critic_extras(m), sizes(self.args.critic_hidden), 1, nn.SiLU).to(self.device)
        self.policy_optimizer = torch.optim.Adam(self.policy.parameters(), eps=1e-5)
        self.critic_optimizer = torch.optim.Adam(self.critic.parameters(), eps=1e-5)

    def start_over(self):
        """Forgets the policy and the special treatment of scarce actions, because there is nothing to gain from it.

        Merely lifting the restrictions is not enough: what the policy has learned around them, such as its opener,
        can be a habit that it never gets rid of. The rounds so far count towards the length of the training.
        """
        self.create_networks()
        self.scarce = None
        self.pilot = (self.round, self.decisions, self.seconds)

    def path(self, name):
        return os.path.join(self.workdir, name)

    def _trajectory_dir(self):
        """Trajectories can be large, so they go to a RAM disk if there is a roomy one."""
        shm = "/dev/shm"
        if not self.args.keep_trajectories and os.path.isdir(shm) and os.access(shm, os.W_OK) \
                and shutil.disk_usage(shm).free > 4e9:
            return shm
        return self.workdir

    def progress(self):
        """0 at the start of the training, 1 at the end.

        Measured in decisions, not rounds: rounds grow over time, and the schedules should follow the amount of data.
        """
        _, pilot_decisions, pilot_seconds = self.pilot
        if self.args.minutes:
            return min(1.0, (self.seconds - pilot_seconds) / max(1e-9, 60 * self.args.minutes - pilot_seconds))
        return min(1.0, (self.decisions - pilot_decisions) / max(1, self.args.decisions - pilot_decisions))

    # --- Simulation ---------------------------------------------------------

    def export(self, name, net, actions=None):
        path = self.path(name)
        write_policy(path, self.expressions, self.offset, self.scale, actions or self.actions, networks.policy_layers(net))
        return path

    def simc_seed(self, number):
        """A different seed for every simulation of a run. simc takes 0 as 'choose one'."""
        return int(np.random.SeedSequence([self.seed, number]).generate_state(1)[0]) or 1

    def collect(self, fights, number, actions=None):
        """Plays fights with the current policy. `actions`: the action lines to use instead of the template's."""
        actions = actions or self.actions
        policy = self.export("policy_training.txt", self.policy, actions)
        path = os.path.join(self.trajectory_dir, f"simc_{os.getpid()}_{self.round + 1:04d}.trajectory")
        try:
            self.simc.collect(policy, path, fights, self.simc_seed(number))
            return Batch.read(path, self.expressions, actions)
        finally:
            if os.path.exists(path) and not self.args.keep_trajectories:
                os.remove(path)

    def evaluate(self, policy_path, hours):
        fights = max(100, int(hours * 3600 / self.mean_length))
        return self.simc.evaluate(policy_path, fights, self.simc_seed(2 ** 31))

    # --- Before the first round ---------------------------------------------

    def probe(self):
        """Measures everything the trainer has to know, in fights of the untrained, almost random policy."""
        start = time.time()
        small = self.collect(40, 2 ** 31 + 1)  # fails quickly if anything is wrong; tells how long and busy fights are
        batch_size = schedule(self.args.batch, 0.0)
        fights = max(PROBE_BATCHES * batch_size * small.fights / len(small),
                     5 * len(networks.HISTORY_SECONDS) * len(self.actions))  # needed by the test for external inputs
        b = self.collect(int(fights), 2 ** 31 + 2)
        if b.damage.sum() <= 0:
            raise TrainingError("the actor does no damage")
        self.mean_length = float(b.length[b.last].mean())
        self.max_time = float(b.length.max()) * 1.02
        self.decisions_per_fight = len(b) / b.fights

        low, high = input_ranges(b.raw)
        self.offset, self.scale = (low + high) / 2, (high - low) / 2

        past = networks.action_history(b.action, b.time, b.last, len(self.actions))
        external, p = trend_module.external_inputs(b.raw, past, b.time, b.length, b.fight)
        self.trend = trend_module.Trend(self.max_time,
                                        trend_module.external_indicators(b.raw, external, self.expressions))
        self.trend.update(b.time, b.duration, b.length, self.trend.active_seconds(b.raw, b.duration, b.last),
                          b.damage / b.damage_rate())

        lockouts = {} if self.args.no_scarce else scarce.find_scarce(
            b.action, b.legal, b.time, b.length, b.last, self.names,
            min(SCARCE_LOCKOUT, SCARCE_FIGHT_PART * self.mean_length))
        step = float(np.median(b.duration[b.duration > 0.05]))
        self.scarce = scarce.ScarceActions(lockouts, self.mean_length, step, SCARCE_WAIT)
        self.seconds += time.time() - start

        with open(self.path("inputs.json"), "w", encoding="utf-8") as f:
            json.dump({e: {"low": float(lo), "high": float(hi), "external": bool(x), "p": float(q)}
                       for e, lo, hi, x, q in zip(self.expressions, low, high, external, p)}, f, indent=1)
        listed = lambda items: ", ".join(items) or "none"
        print(f"probe: {b.fights} fights of {self.mean_length:.0f} s with {self.decisions_per_fight:.0f} decisions each")
        print(f"  actions with long cooldowns: {listed(f'{self.names[a]} ({s:.0f} s)' for a, s in lockouts.items())}")
        print(f"  inputs the policy does not influence: {listed(e for e, x in zip(self.expressions, external) if x)}")
        print(f"  damage trend: {self.trend.describe()}")
        never = [a for a, used in zip(self.actions, b.legal.any(axis=0)) if not used]
        if never:
            print(f"  WARNING: never usable, check the template: {listed(never)}")
        constant = [e for e, lo, hi in zip(self.expressions, b.raw.min(axis=0), b.raw.max(axis=0)) if lo == hi]
        if constant:
            print(f"  note: inputs that never changed: {listed(constant)}")
        self.baseline = self.evaluate(None, self.args.eval_hours)
        print(f"  the profile's action list does {self.baseline[0]:,.0f} ± {self.baseline[1]:,.0f} DPS", flush=True)

    # --- One round ----------------------------------------------------------

    def train_round(self):
        start, progress = time.time(), self.progress()
        torch.manual_seed(self.simc_seed(self.round))

        # Play fights.
        phase = progress / SCARCE_UNTIL
        restricted = bool(self.scarce) and phase < 1
        actions = self.actions
        if restricted:
            actions = self.scarce.restrict(self.actions, phase, np.random.default_rng([self.seed, self.round]))
        fights = max(20, round(schedule(self.args.batch, progress) / self.decisions_per_fight))
        b = self.collect(fights, self.round, actions)
        self.decisions_per_fight = len(b) / b.fights
        simulated = time.time()

        # Rewards: damage minus the trend. The trend is updated afterwards, so no fight influences its own baseline.
        damage = b.damage / b.damage_rate()
        active = self.trend.active_seconds(b.raw, b.duration, b.last)
        reward = (damage - self.trend.expected(b.time, b.duration, b.length, active)) / REWARD_UNIT
        self.trend.update(b.time, b.duration, b.length, active, damage)

        # One array holds the critic's inputs; the policy's inputs are its first columns.
        n = len(self.expressions)
        x = torch.from_numpy(np.concatenate([
            self.normalized(b.raw),
            networks.critic_extras(b.action, b.time, b.last, b.length, len(self.actions), self.max_time)], axis=1))
        x = x.to(self.device)
        legal, action = torch.from_numpy(b.legal).to(self.device), torch.from_numpy(b.action).to(self.device)
        old_log_prob = torch.from_numpy(b.log_prob).to(self.device)
        parity = self.check_parity(x[:, :n], legal, action, old_log_prob)
        if self.widen_ranges(b.raw):
            x[:, :n] = torch.from_numpy(self.normalized(b.raw)).to(self.device)

        # Advantages from the critic as it was before this round.
        tau, critic_tau = schedule(self.args.tau, progress), schedule(self.args.critic_tau, progress)
        critic_lr = CRITIC_LR[0] * (CRITIC_LR[1] / CRITIC_LR[0]) ** progress
        value = self.values(x)
        rounds = self.round - self.pilot[0]  # rounds that the current networks have seen
        if rounds == 0:
            for _ in range(CRITIC_WARMUP):
                self.fit_critic(x, value + gae(reward, value, b.time, b.last, critic_tau), critic_lr)
                value = self.values(x)
        # Every fight counts equally towards the mean DPS, so a decision in a short fight matters more.
        weight = self.mean_length / b.length
        normal = gae(reward, value, b.time, b.last, tau)
        advantage = self.to_tensor((normal - normal.mean()) / normal.std() * weight)
        split = scarce_advantage = opportunities_taken = None
        if restricted:
            split = self.scarce.split(legal, action)
            opportunities_taken = split.share_taken()
            far = gae(reward, value, b.time, b.last, self.scarce.advantage_seconds(phase, tau))
            decided = far[split.opportunity.cpu().numpy()]
            if len(decided) > 1:
                scarce_advantage = self.to_tensor((far - decided.mean()) / max(decided.std(), 1e-6) * weight)
            else:
                split = None
        target = value + gae(reward, value, b.time, b.last, critic_tau)
        to_go = networks.returns_to_go(reward, b.last)

        # Update both networks.
        entropy, kl, epochs = self.update_policy(x[:, :n], legal, action, old_log_prob, advantage, split, scarce_advantage,
                                                 schedule(self.args.lr, progress), schedule(self.args.entropy, progress))
        for _ in range(self.args.epochs):
            self.fit_critic(x, target, critic_lr)
        decay = min(AVERAGING, (rounds + 1) / (rounds + 10))  # short memory at first
        with torch.no_grad():
            for a, p in zip(self.average.parameters(), self.policy.parameters()):
                a.lerp_(p, 1 - decay)

        self.round += 1
        self.decisions += len(b)
        self.seconds += time.time() - start
        dps, dps_se = b.dps()
        return {"round": self.round, "progress": self.progress(), "seconds": self.seconds, "fights": b.fights,
                "decisions": len(b), "dps": dps, "dps_se": dps_se, "entropy": entropy, "kl": kl, "epochs": epochs,
                "opportunities_taken": opportunities_taken, "critic_score": 1 - np.var(to_go - value) / np.var(to_go), "advantage_std": normal.std(),
                "parity": parity, "t_sim": simulated - start, "t_update": time.time() - simulated}

    def to_tensor(self, a):
        return torch.from_numpy(a.astype(np.float32)).to(self.device)

    def normalized(self, raw):
        """The network's inputs, as simc computes them."""
        x = (raw - self.offset.astype(np.float32)) / self.scale.astype(np.float32)
        return np.clip(x, -NORM_LIMIT, NORM_LIMIT, out=x)

    def widen_ranges(self, raw):
        """Once a better policy reaches values far outside the range seen so far, uses the larger range from now on.
        Returns whether anything changed."""
        low, high = input_ranges(raw)
        out = np.maximum(np.abs(low - self.offset), np.abs(high - self.offset)) / self.scale > WIDEN
        out &= raw.std(axis=0) > 1e-9
        if not out.any():
            return False
        low = np.where(out, np.minimum(low, self.offset - self.scale), self.offset - self.scale)
        high = np.where(out, np.maximum(high, self.offset + self.scale), self.offset + self.scale)
        offset = np.where(out, (low + high) / 2, self.offset)
        scale = np.where(out, (high - low) / 2, self.scale)
        for net, optimizer in ((self.policy, self.policy_optimizer), (self.average, None),
                               (self.critic, self.critic_optimizer)):
            networks.change_input_scaling(net, optimizer, self.offset, self.scale, offset, scale)
        self.offset, self.scale = offset, scale
        print("  wider input range: " + ", ".join(f"{self.expressions[j]} {low[j]:.4g}..{high[j]:.4g}"
                                                  for j in np.flatnonzero(out)))
        return True

    def check_parity(self, x, legal, action, old_log_prob):
        """Do we compute the same probabilities as simc? Otherwise the update would be wrong without any other symptom."""
        ours = in_chunks(lambda s: masked_log_probs(self.policy, x[s], legal[s]).gather(1, action[s, None])[:, 0], len(x))
        parity = float((ours - old_log_prob).abs().max())
        if not parity <= MAX_PARITY:  # also true for NaN
            raise TrainingError(f"simc and the trainer disagree about the policy's probabilities (by up to {parity:.3g})")
        return parity

    def values(self, x):
        return in_chunks(lambda s: self.critic(x[s])[:, 0], len(x)).cpu().numpy().astype(np.float64)

    def minibatches(self, n):
        size = self.args.minibatch
        for index in torch.randperm(n, device=self.device).split(size):
            if len(index) >= size // 2 or n < size:  # a small remainder would be a noisy step
                yield index

    def fit_critic(self, x, target, lr):
        target = self.to_tensor(target)
        for group in self.critic_optimizer.param_groups:
            group["lr"] = lr
        for index in self.minibatches(len(x)):
            loss = ((self.critic(x[index])[:, 0] - target[index]) ** 2).mean()
            self.critic_optimizer.zero_grad(set_to_none=True)
            loss.backward()
            nn.utils.clip_grad_norm_(self.critic.parameters(), CRITIC_GRAD_NORM)
            self.critic_optimizer.step()

    def update_policy(self, x, legal, action, old_log_prob, advantage, split, scarce_advantage, lr, entropy_bonus):
        """PPO. Returns (entropy, KL divergence, epochs done)."""
        def clipped(log_ratio, adv):
            ratio = log_ratio.exp()
            return torch.min(ratio * adv, ratio.clamp(1 - CLIP, 1 + CLIP) * adv)

        if split:
            def old_first(s):
                log_probs = masked_log_probs(self.policy, x[s], legal[s])
                return split.factors(log_probs, log_probs.gather(1, action[s, None])[:, 0], s)[0]
            old_scarce = in_chunks(old_first, len(x))
            old_other = old_log_prob - old_scarce
        waiting = torch.tensor([name == "nothing" for name in self.names], device=self.device)
        for group in self.policy_optimizer.param_groups:
            group["lr"] = lr
        for epoch in range(1, self.args.epochs + 1):
            kls, entropies = [], []
            for index in self.minibatches(len(x)):
                log_probs = masked_log_probs(self.policy, x[index], legal[index])
                log_prob = log_probs.gather(1, action[index, None])[:, 0]
                entropy = decision_entropy(log_probs, waiting).mean()
                log_ratio = log_prob - old_log_prob[index]
                if split:  # two decisions, each with its own advantage; see scarce.py
                    first, second = split.factors(log_probs, log_prob, index)
                    gain = clipped(second - old_other[index], advantage[index]).mean()
                    scarce_gain = clipped(first - old_scarce[index], scarce_advantage[index])
                    gain = gain + (split.opportunity[index] * scarce_gain).mean()
                else:
                    gain = clipped(log_ratio, advantage[index]).mean()
                loss = -gain - entropy_bonus * entropy
                self.policy_optimizer.zero_grad(set_to_none=True)
                loss.backward()
                nn.utils.clip_grad_norm_(self.policy.parameters(), POLICY_GRAD_NORM)
                self.policy_optimizer.step()
                with torch.no_grad():
                    kls.append((log_ratio.exp() - 1 - log_ratio).mean())
                    entropies.append(entropy)
            kl = float(torch.stack(kls).mean())
            if kl > MAX_KL:
                break
        return float(torch.stack(entropies).detach().mean()), kl, epoch

    # --- Checkpoints --------------------------------------------------------

    def setup(self):
        """What a run is made of. A run can only be continued if none of it changes."""
        with open(self.args.profile, "rb") as f:
            profile = hashlib.sha256(f.read()).hexdigest()
        return {"inputs": self.expressions, "actions": self.actions, "profile": profile,
                "--simc-arg": self.args.simc_arg, "options in --simc": (self.args.simc or "").split()[1:],
                "--hidden": sizes(self.args.hidden), "--critic-hidden": sizes(self.args.critic_hidden),
                "--no-scarce": self.args.no_scarce}

    MODULES = ("policy", "average", "critic", "policy_optimizer", "critic_optimizer")
    VALUES = ("seed", "round", "decisions", "seconds", "pilot", "offset", "scale", "max_time", "mean_length",
              "decisions_per_fight", "trend", "scarce", "baseline")

    def save(self):
        state = {"setup": self.setup()}
        state.update({k: getattr(self, k).state_dict() for k in self.MODULES})
        state.update({k: getattr(self, k) for k in self.VALUES})
        torch.save(state, self.path("checkpoint.tmp"))
        os.replace(self.path("checkpoint.tmp"), self.path("checkpoint.pt"))
        self.last_checkpoint = time.time()

    def read_checkpoint(self):
        path = self.path("checkpoint.pt")
        if not os.path.exists(path):
            return None
        # weights_only=False because the checkpoint also holds NumPy arrays and our own classes.
        state = torch.load(path, map_location=self.device, weights_only=False)
        now = self.setup()
        changed = [k for k, v in state["setup"].items() if v != now[k]]
        if changed:
            raise TrainingError(f"{self.workdir} contains a run with different {', '.join(changed)}. "
                                "Use another --workdir, or delete this one to start over.")
        return state

    def restore(self, state):
        for k in self.MODULES:
            getattr(self, k).load_state_dict(state[k])
        for k in self.VALUES:
            setattr(self, k, state[k])

    # --- The whole training -------------------------------------------------

    def run(self):
        if self.round > 0 and self.progress() >= 1:
            raise TrainingError(f"this run is already finished, see {self.path('policy_final.txt')}. "
                                "Use more --decisions or --minutes to continue it.")
        new = self.round == 0
        if new:
            print(f"output: {self.workdir}  seed: {self.seed}", flush=True)
            print("measuring the fight with an untrained policy (the very first run also compiles some code) ...", flush=True)
            self.probe()
        else:
            print(f"continuing {self.workdir} after round {self.round}", flush=True)
        rows = [] if new else self.logged_rounds()
        with open(self.path("log.csv"), "w", newline="", encoding="utf-8") as f:
            log = csv.DictWriter(f, LOG_COLUMNS)
            log.writeheader()
            log.writerows(rows)
            while self.progress() < 1:
                row = self.train_round()
                finished = self.progress() >= 1
                if finished or self.round % self.args.eval_every == 0:
                    policy = self.export("policy_final.txt" if finished else f"policy_{self.round:04d}.txt", self.average)
                    hours = self.args.eval_hours * (10 if finished else 1)
                    if finished:
                        print("final evaluation ...", flush=True)
                        self.save()
                        self.baseline = self.evaluate(None, hours)
                    dps, se = self.evaluate(policy, hours)
                    row.update(eval_dps=dps, eval_se=se, eval_gain=dps / self.baseline[0] - 1)
                log.writerow({k: f"{v:.6g}" if isinstance(v, float) else v for k, v in row.items()})
                f.flush()
                self.report(row)
                if (SCARCE_PILOT[0] <= row["progress"] < SCARCE_PILOT[1]
                        and (row["opportunities_taken"] or 0) >= SCARCE_ALWAYS):
                    print("  The policy uses its long cooldowns as soon as it can, so there is no point in saving them.\n"
                          "  Training starts over without restricting them.", flush=True)
                    self.start_over()
                if finished or time.time() - self.last_checkpoint > CHECKPOINT_SECONDS:
                    self.save()
        gain, error = row["eval_gain"], math.hypot(row["eval_se"], self.baseline[1]) / self.baseline[0]
        print(f"\naction list: {self.baseline[0]:,.0f} ± {self.baseline[1]:,.0f} DPS\n"
              f"policy:      {row['eval_dps']:,.0f} ± {row['eval_se']:,.0f} DPS ({gain:+.2%} ± {error:.2%})\n"
              f"wrote {self.path('policy_final.txt')}")

    def logged_rounds(self):
        """Log rows of the rounds up to the checkpoint; later ones were lost and will be repeated."""
        if not os.path.exists(self.path("log.csv")):
            return []
        with open(self.path("log.csv"), newline="", encoding="utf-8") as f:
            return [row for row in csv.DictReader(f) if int(row["round"]) <= self.round]

    def report(self, row):
        text = (f"round {row['round']:4d} {row['progress']:4.0%}  {row['seconds']:5.0f} s  "
                f"dps {row['dps']:,.0f} ± {row['dps_se']:,.0f}  "
                f"entropy {row['entropy']:.3f}  kl {row['kl']:.4f}  critic {row['critic_score']:.2f}  "
                f"[{row['decisions'] / 1000:.0f}k decisions, sim {row['t_sim']:.1f} s, update {row['t_update']:.1f} s]")
        if "eval_dps" in row:
            text += (f"\n  evaluation: {row['eval_dps']:,.0f} ± {row['eval_se']:,.0f} DPS, "
                     f"{row['eval_gain']:+.2%} vs the action list")
            text += f"\n  damage trend: {self.trend.describe()}"
        print(text, flush=True)


def main():
    try:
        Trainer(parse_args()).run()
    except TrainingError as e:
        sys.exit(f"\nerror: {e}")
    except KeyboardInterrupt:
        sys.exit("\nstopped. Run the same command again to continue from the last checkpoint.")


if __name__ == "__main__":
    main()
