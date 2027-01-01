#!/usr/bin/env python3
"""Helps to write policy templates. Two steps:

    python make_template.py draft --profile my_actor.simc my_spec.txt      look at the profile, write a description
    python make_template.py build my_spec.txt my_template.txt              turn the description into a template

The first step runs simc with the profile's own action list and lists the buffs, debuffs, cooldowns and actions it finds.
Edit the result: remove what does not matter, add what is missing. The second step does not need simc.

A description has one item per line; '#' starts a comment.

    buff NAME [stacks=N] [react]       react: a proc that a player needs time to notice
    debuff NAME [stacks=N] [react]
    dot NAME
    cooldown NAME [charges=N]
    resource NAME [step=N max=M]       adds the thresholds N, 2N, ... up to M
    prev_gcd NAME NAME ...             which of these spells was cast last?
    casting NAME NAME ...              is this spell being cast, and for how much longer?
    in_flight NAME NAME ...            is this spell on its way to the target, and for how much longer?
    input EXPRESSION                   any other sim expression, used as it is
    action ACTION LINE                 a choice for the policy

Numbers are also given as thresholds ('at least 3 stacks') and times in GCDs ('within the next 8 GCDs'), because the policies
turned out better with those than with the plain numbers alone.
"""

import argparse
import json
import os
import re
import sys
import tempfile

GCDS = 8  # times are resolved in GCDs up to this many


class TemplateError(Exception):
    """A problem the user can fix."""


# ---------------------------------------------------------------------------
# Description -> template
# ---------------------------------------------------------------------------

def in_gcds(seconds):
    """A time in GCDs, from 0 to GCDS. (In simc, % divides and >? takes the minimum.)"""
    return f"((({seconds}%gcd.max)>?{GCDS})%{GCDS})"


def at_least(expression, values):
    return [f"({expression}>={v})" for v in values]


def aura(kind, name, stacks, react):
    """Inputs for a buff or debuff."""
    amount, remains = ("react", "react_remains") if react else ("stack", "remains")
    amount, remains = f"{kind}.{name}.{amount}", f"{kind}.{name}.{remains}"
    return [amount] + (at_least(amount, range(1, stacks + 1)) if stacks > 1 else []) + [remains, in_gcds(remains)]


def cooldown(name, charges):
    c = f"cooldown.{name}"
    return ([f"{c}.charges_fractional"] + at_least(f"{c}.charges", range(1, charges + 1))
            + [f"{c}.recharge_time", in_gcds(f"{c}.recharge_time")])


BASELINE = ["fight_remains", in_gcds("fight_remains"), "spell_haste"] + aura("buff", "bloodlust", 1, False)


def parse_options(words, numbers=(), flags=()):
    options = dict.fromkeys(flags, False)
    for word in words:
        key, _, value = word.partition("=")
        if key in flags and not value:
            options[key] = True
        elif key in numbers and value.isdigit() and int(value) > 0:
            options[key] = int(value)
        else:
            raise TemplateError(f"unknown option '{word}'")
    return options


def item_inputs(kind, words):
    """The inputs for one line of the description."""
    if not words:
        raise TemplateError(f"'{kind}' needs a name")
    name, rest = words[0], words[1:]
    if kind in ("buff", "debuff"):
        options = parse_options(rest, numbers=("stacks",), flags=("react",))
        return aura(kind, name, options.get("stacks", 1), options["react"])
    if kind == "dot":
        parse_options(rest)
        return [f"dot.{name}.remains", in_gcds(f"dot.{name}.remains")]
    if kind == "cooldown":
        return cooldown(name, parse_options(rest, numbers=("charges",)).get("charges", 1))
    if kind == "resource":
        options = parse_options(rest, numbers=("step", "max"))
        if len(options) == 1:
            raise TemplateError("a resource needs both step= and max=, or neither")
        return [name] + (at_least(name, range(options["step"], options["max"] + 1, options["step"])) if options else [])
    if kind == "prev_gcd":
        return [f"prev_gcd.1.{n}" for n in words]
    if kind == "casting":
        return [f"action.{n}.{x}" for n in words for x in ("executing", "execute_remains")]
    if kind == "in_flight":
        return [f"action.{n}.{x}" for n in words for x in ("in_flight", "in_flight_remains")]
    if kind == "input":
        if rest:
            raise TemplateError("an expression must not contain spaces")
        return [name]
    raise TemplateError(f"unknown kind '{kind}'")


def build(description):
    """Turns the text of a description into (inputs, actions)."""
    inputs, actions = list(BASELINE), []
    for number, line in enumerate(description.splitlines(), 1):
        kind, *words = line.split("#")[0].split() or [""]
        if not kind:
            continue
        try:
            if kind == "action":
                actions.append(" ".join(words))
            else:
                inputs += item_inputs(kind, words)
        except TemplateError as e:
            raise TemplateError(f"line {number}: {e}") from None
    inputs = list(dict.fromkeys(inputs))  # without repetitions
    if len(actions) < 2:
        raise TemplateError("the description needs at least two actions")
    waiting = [a.split(",")[0] == "nothing" for a in actions]
    if waiting != sorted(waiting):
        raise TemplateError("all 'nothing' actions must come last")
    if any("use_while_casting=1" in a for a in actions) and not any(waiting):
        raise TemplateError("with actions that are used while casting, the policy also needs a way to not use them: "
                            "add 'action nothing,ctx=6' and 'action nothing,ctx=6,avail=1' at the end")
    return inputs, actions


def template_text(inputs, actions):
    return "\n".join(["version 1", f"inputs {len(inputs)}"] + [f"{i} 0 1" for i in inputs]
                     + [f"actions {len(actions)}"] + actions) + "\n"


# ---------------------------------------------------------------------------
# Profile -> description
# ---------------------------------------------------------------------------

NOT_ACTIONS = {"call_action_list", "run_action_list", "variable", "cycling_variable", "snapshot_stats", "wait", "pool_resource",
               "invoke_external_buff", "cancel_buff", "cancel_action", "flask", "food", "augmentation", "use_item", "use_items"}


RESOURCES = {"rage", "focus", "energy", "combo_points", "runic_power", "rune", "soul_shard", "holy_power", "astral_power",
             "maelstrom", "chi", "insanity", "fury", "essence"}

# Parts of the action list that are covered by other lines, or that only mean something for a particular action.
HANDLED = re.compile(r"(buff|debuff|dot|cooldown|talent|variable|prev_gcd|action|equipped|gcd|hero_tree|set_bonus|prev|prev_off_gcd"
                     r"|fight_remains|fight_style|expected_combat_length|movement|cooldown_react|react|charges|charges_fractional"
                     r"|full_recharge_time|recharge_time|remains|up|down|ticking|refreshable|cast_time|execute_time|travel_time"
                     r"|duration|target.debuff|trinket.\d.(is|has|cast|proc|cooldown.duration))\b")


class Probe:
    """Asks simc about a profile."""

    def __init__(self, simc, directory):
        self.simc, self.directory = simc, directory

    def report(self):
        """(JSON report, text of the action list)"""
        report, actions = os.path.join(self.directory, "report.json"), os.path.join(self.directory, "actions.txt")
        self.simc.run([f"json2={report}", f"save_actions={actions}"], 200, 1)
        with open(report, encoding="utf-8") as f:
            sim = json.load(f)["sim"]
        with open(actions, encoding="utf-8") as f:
            return sim, f.read()

    def values(self, expressions, actions):
        """(largest value, does it change?) of every expression over some random fights; None if simc does not know it."""
        import numpy as np
        from ppo_common import TrainingError, write_policy
        from read_trajectory import read_trajectory
        policy, trajectory = os.path.join(self.directory, "policy.txt"), os.path.join(self.directory, "fights.trajectory")
        layer = (np.zeros((len(actions), len(expressions))), np.zeros(len(actions)), "linear")
        write_policy(policy, expressions, [0] * len(expressions), [1] * len(expressions), actions, [layer])
        try:
            self.simc.collect(policy, trajectory, 20, 1)
            seen = read_trajectory(trajectory).features
            high, low = seen.max(axis=0).tolist(), seen.min(axis=0).tolist()
            return {e: (h, h > lo) for e, h, lo in zip(expressions, high, low)}
        except TrainingError:
            if len(expressions) == 1:
                return {expressions[0]: None}
            half = len(expressions) // 2  # narrow down the unknown ones
            return {**self.values(expressions[:half], actions), **self.values(expressions[half:], actions)}


def draft(probe):
    sim, action_list = probe.report()
    player = sim["players"][0]
    lines = re.findall(r"^actions[^=]*=/?(.*)$", action_list, re.MULTILINE)

    # Actions: everything the action list used in some fight, with its off-GCD flags.
    executed = {s["name"] for s in player["stats"] if s["num_executes"]["mean"] > 0}
    flags = {}
    for line in lines:
        name, *options = line.split(",")
        if name in executed and name not in NOT_ACTIONS:
            flags.setdefault(name, set()).update(o for o in options if o in ("use_off_gcd=1", "use_while_casting=1"))
    precombat = set(re.findall(r"^actions\.precombat[^=]*=/?([a-z_]+)", action_list, re.MULTILINE))
    default = {line.split(",")[0] for line in re.findall(r"^actions(?!\.precombat)[^=]*=/?(.*)$", action_list, re.MULTILINE)}
    names = [n for n in flags if n in default or n not in precombat]
    if len(names) < 2:
        raise TemplateError("the profile's action list uses fewer than two actions")
    actions = [",".join([n] + sorted(flags[n])) for n in names]

    def mentioned(kind):
        return set(re.findall(rf"\b{kind}\.([a-z_0-9]+)\.", action_list))

    buffs = list(dict.fromkeys(b["name"] for b in player["buffs"] if b["name"] != "bloodlust"))
    debuffs = list(dict.fromkeys(b["name"] for t in sim.get("targets", []) for b in t.get("buffs") or []))
    dots = sorted(mentioned("dot"))
    wanted = ([f"buff.{n}.max_stack" for n in buffs] + [f"debuff.{n}.max_stack" for n in debuffs]
              + [f"dot.{n}.remains" for n in dots]
              + [f"cooldown.{n}.{x}" for n in names for x in ("max_charges", "duration")]
              + [f"action.{n}.{x}" for n in names for x in ("gcd", "cast_time", "travel_time")])
    value = {e: v[0] if v else None for e, v in probe.values(wanted, actions).items()}

    out = ["# Draft by make_template.py, to be edited. Worth checking:",
           "# - Which buffs are procs that a player has to notice first? They need 'react'.",
           "# - Lines that are commented out were found in the fights, but the action list does not use them. They can still",
           "#   be valuable. Leave out what a player cannot see, such as internal counters of the sim.",
           "# - Is everything here that a good player looks at?", ""]

    for kind, found in (("buff", buffs), ("debuff", debuffs)):
        for n in sorted(found, key=lambda n: n not in mentioned(kind)):
            stacks = value[f"{kind}.{n}.max_stack"]
            if stacks is None:
                continue
            words = [kind, n] + ([f"stacks={stacks:.0f}"] if stacks > 1 else [])
            words += ["react"] if f"{kind}.{n}.react" in action_list else []
            out.append(("" if n in mentioned(kind) else "# ") + " ".join(words))
    out += [f"dot {n}" for n in dots if value[f"dot.{n}.remains"]]
    out.append("")
    for n in names:
        if value[f"cooldown.{n}.duration"]:
            charges = value[f"cooldown.{n}.max_charges"] or 1
            out.append(f"cooldown {n}" + (f" charges={charges:.0f}" if charges > 1 else ""))
    out.append("")
    on_gcd = [n for n in names if value[f"action.{n}.gcd"]]
    out.append("prev_gcd " + " ".join(on_gcd))
    while_casting = any("use_while_casting=1" in a for a in actions)
    if while_casting:
        out += ["input gcd.remains", "casting " + " ".join(n for n in on_gcd if value[f"action.{n}.cast_time"])]
    flying = [n for n in on_gcd if f"action.{n}.in_flight" in action_list]
    if flying:
        out.append("in_flight " + " ".join(flying))

    # Whatever else the action list looks at.
    conditions = " ".join(o.split("=", 1)[1] for line in lines for o in line.split(",") if o.startswith(("if=", "value=")))
    others = [t for t in sorted(set(re.findall(r"[a-z_][a-z_0-9.]*", conditions))) if not HANDLED.match(t)]
    value = probe.values(others + [f"{r}.max" for r in others if r in RESOURCES], actions) if others else {}
    for r in others:
        if r in RESOURCES and value[r] and value[f"{r}.max"]:
            limit = value[f"{r}.max"][0]
            step = 5 * round(limit / 25) if limit >= 25 else 1
            out.append(f"resource {r} step={step} max={limit:.0f}")
    changing = [t for t in others if t not in RESOURCES and value[t] and value[t][1]]
    if changing:
        out += ["", "# Also used by the action list:"] + [f"# input {t}" for t in changing]

    out += [""] + [f"action {a}" for a in actions]
    if any(line.startswith(("use_item", "use_items")) for line in lines):
        out.append("# action use_items")
    if while_casting:
        out += ["action nothing,ctx=6", "action nothing,ctx=6,avail=1"]
    return "\n".join(out) + "\n"


# ---------------------------------------------------------------------------

def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    p = commands.add_parser("draft", help="write a description of a profile")
    p.add_argument("--profile", required=True, help="the actor's .simc profile, with an action list")
    p.add_argument("--simc", default=None, help="simc command, as for train_ppo.py")
    p.add_argument("output", help="description to write")
    p = commands.add_parser("build", help="turn a description into a template")
    p.add_argument("description")
    p.add_argument("output", help="template to write")
    args = parser.parse_args()
    if os.path.exists(args.output) and args.command == "draft":
        sys.exit(f"error: {args.output} exists already; it may contain your changes")
    try:
        if args.command == "draft":
            from ppo_common import Simc, TrainingError, find_simc
            with tempfile.TemporaryDirectory() as directory:
                command = args.simc or find_simc()
                if not command:
                    sys.exit("error: simc not found. Pass its location with --simc.")
                try:
                    text = draft(Probe(Simc(command, args.profile, [], os.path.join(directory, "simc.log")), directory))
                except TrainingError as e:
                    sys.exit(f"error: {e}")
            hint = "Edit it, then run the 'build' command."
        else:
            with open(args.description, encoding="utf-8") as f:
                inputs, actions = build(f.read())
            text, hint = template_text(inputs, actions), f"{len(inputs)} inputs, {len(actions)} actions"
    except (TemplateError, OSError) as e:
        sys.exit(f"error: {e}")
    with open(args.output, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    print(f"wrote {args.output}. {hint}")


if __name__ == "__main__":
    main()
