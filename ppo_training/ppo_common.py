"""Policy files and running simc. Everything the trainer knows about simc's interface is in this file."""

import json
import os
import shutil
import subprocess

import numpy as np


class TrainingError(RuntimeError):
    """A problem the user can fix. Shown without a stack trace."""


# ---------------------------------------------------------------------------
# Policy files (format version 1, see engine/player/nn_policy.hpp)
# ---------------------------------------------------------------------------

def _content_lines(path):
    with open(path, encoding="utf-8") as f:
        for raw in f:
            line = raw.strip()
            if line and not line.startswith("#"):
                yield line


def read_policy_header(path):
    """Reads the version, inputs and actions sections of a policy file; the layers are ignored.

    Returns (expressions, actions). The offsets and scales of the inputs are ignored too, because the
    trainer measures its own.
    """
    lines = _content_lines(path)

    def following(what):
        line = next(lines, None)
        if line is None:
            raise TrainingError(f"{path}: unexpected end of file, expected {what}")
        return line

    def keyed(key):
        parts = following(f"'{key} <n>'").split()
        if len(parts) != 2 or parts[0] != key or not parts[1].isdigit():
            raise TrainingError(f"{path}: expected '{key} <n>', got '{' '.join(parts)}'")
        return int(parts[1])

    if keyed("version") != 1:
        raise TrainingError(f"{path}: unsupported version")
    expressions = []
    for _ in range(keyed("inputs")):
        parts = following("an input line").split()
        if len(parts) != 3:
            raise TrainingError(f"{path}: an input line must be '<expression> <offset> <scale>' with no spaces "
                                f"in the expression, got '{' '.join(parts)}'. Is the 'inputs' count right?")
        expressions.append(parts[0])
    actions = [following("an action line") for _ in range(keyed("actions"))]
    extra = next(lines, None)
    if extra is not None and not extra.startswith("layer "):
        raise TrainingError(f"{path}: unexpected line after the actions: '{extra}'. Is the 'actions' count right?")
    for what, items in (("input", expressions), ("action", actions)):
        duplicates = sorted({x for x in items if items.count(x) > 1})
        if duplicates:
            raise TrainingError(f"{path}: duplicate {what} '{duplicates[0]}'")
    return expressions, actions


def write_policy(path, expressions, offsets, scales, actions, layers):
    """Writes a policy file. layers: list of (W [n_out, n_in], b [n_out], activation)."""
    def fmt(x):
        return f"{float(x):.17g}"

    out = ["version 1", f"inputs {len(expressions)}"]
    out += [f"{e} {fmt(o)} {fmt(s)}" for e, o, s in zip(expressions, offsets, scales)]
    out += [f"actions {len(actions)}"] + list(actions)
    for W, b, activation in layers:
        n_out, n_in = W.shape
        out.append(f"layer {n_in} {n_out} {activation}")
        out += [" ".join(fmt(w) for w in row) for row in W]
        out.append(" ".join(fmt(x) for x in b))
    tmp = path + ".tmp"
    with open(tmp, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    os.replace(tmp, path)


def add_condition(action_line, condition):
    """The action line with one more condition, joined to an existing if= by 'and'."""
    options = action_line.split(",")
    for i, option in enumerate(options[1:], 1):
        if option.startswith("if="):
            options[i] = f"if=({option[3:]})&({condition})"
            return ",".join(options)
    return f"{action_line},if={condition}"


# ---------------------------------------------------------------------------
# Running simc
# ---------------------------------------------------------------------------

def find_simc():
    """Looks for simc in the current directory, in this source tree and on the PATH."""
    repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for directory in (os.getcwd(), repo, os.path.join(repo, "engine"), os.path.join(repo, "build")):
        for name in ("simc", "simc.exe", "simc64.exe"):
            path = os.path.join(directory, name)
            if os.path.isfile(path) and os.access(path, os.X_OK):
                return path
    return shutil.which("simc") or shutil.which("simc64")


class Simc:
    """Runs one profile. `command` may contain options that have to come before the profile."""

    def __init__(self, command, profile, extra_args, log_path):
        # A plain path may contain spaces; a command with options is split on them.
        self.command = [command] if os.path.isfile(command) else command.split()
        if not self.command or shutil.which(self.command[0]) is None:
            raise TrainingError(f"simc not found: '{command}'. Pass its location with --simc.")
        self.profile, self.extra_args, self.log_path = profile, list(extra_args), log_path

    def run(self, actor_options, iterations, seed):
        # The trainer's own options come last, so they win over the profile and --simc-arg. target_error would
        # make simc choose the number of fights, and deterministic would repeat the same fights every round.
        command = (self.command + [self.profile] + actor_options + self.extra_args
                   + [f"iterations={iterations}", f"seed={seed}", "target_error=0", "deterministic=0"])
        with open(self.log_path, "w", encoding="utf-8") as log:
            log.write(" ".join(command) + "\n\n")
            log.flush()
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT).returncode
        if code != 0:
            with open(self.log_path, encoding="utf-8", errors="replace") as log:
                tail = "".join(log.readlines()[2:][-15:])
            raise TrainingError(f"simc failed with exit code {code}; its last output was\n\n{tail}\n"
                                f"The command and the complete output are in {self.log_path}")

    def collect(self, policy_path, trajectory_path, iterations, seed):
        """Plays fights with randomly sampled actions and records every decision."""
        # simc discards its first iteration, hence one more.
        self.run([f"policy={policy_path}", f"trajectory={trajectory_path}"], iterations + 1, seed)
        if not os.path.exists(trajectory_path):
            raise TrainingError(f"simc did not write {trajectory_path}. Was it built from a branch that supports "
                                f"policy training? See {self.log_path}")

    def evaluate(self, policy_path, iterations, seed):
        """Mean DPS and its standard error; always the best-rated action. Without a policy: the action list."""
        report = self.log_path + ".json"
        self.run(([f"policy={policy_path}"] if policy_path else []) + [f"json2={report}"], iterations + 1, seed)
        with open(report, encoding="utf-8") as f:
            players = json.load(f)["sim"]["players"]
        os.remove(report)
        if len(players) != 1:
            raise TrainingError(f"the profile defines {len(players)} actors "
                                f"({', '.join(p['name'] for p in players)}); train with exactly one")
        dps = players[0]["collected_data"]["dps"]
        return float(dps["mean"]), float(dps.get("mean_std_dev", float("nan")))


# ---------------------------------------------------------------------------
# Input ranges
# ---------------------------------------------------------------------------

NEVER = 1e5  # simc reports events that never happen as times of this size or more


def input_ranges(raw):
    """Smallest and largest value of every input, ignoring 'never'. Constant inputs get a range of 1."""
    real = np.abs(raw) < NEVER
    low = np.where(real, raw, np.inf).min(axis=0).astype(np.float64)
    high = np.where(real, raw, -np.inf).max(axis=0).astype(np.float64)
    seen = low <= high
    low, high = np.where(seen, low, 0.0), np.where(seen, high, 1.0)
    constant = high - low < 1e-6
    return np.where(constant, np.minimum(low, 0.0), low), np.where(constant, np.maximum(high, 1.0), high)
