# PPO training of action-selection policies

This directory contains a trainer that learns an action-selection policy for an actor
with reinforcement learning (PPO). The policy is a small neural network: it reads a set
of sim expressions describing the current state and scores each of a fixed list of
actions; the actor then uses the highest-scoring action that is currently usable.

The trainer runs in rounds. Each round it:

1. writes the current network to a policy file,
2. runs simc with that policy, which records every decision the actor made into a
   trajectory file,
3. updates the network from the trajectory.

simc does all the simulating and runs the network itself; Python only does the
learning. Nothing is exchanged between the two during a sim.

## Requirements

- Python 3.10 or newer with NumPy, PyTorch and Numba (`pip install numpy torch numba`).
  A GPU is optional.

## Quick start

```
python ppo_training/train_ppo.py --profile my_actor.simc --template my_template.txt
```

The trained policy ends up in `runs/my_actor/policy_final.txt`, and the last lines of the
output compare it with the profile's own action list. See
[Using the trained policy](#using-the-trained-policy) for how to sim with it.

The defaults are meant to work for any actor and any fight; the only thing that needs
thought is the template. simc is looked for in the current directory, in this source
tree and on the PATH; use `--simc` if it is somewhere else.

## Preparing the policy template

The template tells the trainer which inputs the network sees and which actions it chooses
from. It uses the policy file format without the network layers:

```
# Comments and blank lines are ignored.
version 1
inputs 5
buff.fingers_of_frost.stack 0 1
buff.brain_freeze.react_remains 0 1
debuff.freezing.stack 0 1
cooldown.frozen_orb.remains 0 1
fight_remains 0 1
actions 5
frostbolt
glacial_spike
ice_lance
flurry
frozen_orb
```

### Inputs

Each input line is `<expression> <offset> <scale>`. In a template the offset and scale
are placeholders: write `0 1`. The trainer measures every input before the first round and
computes the normalization itself, so you never need to know an expression's range.

**`fight_remains` is required.** The trainer uses it to find out how long each fight lasts.

[`make_template.py`](#generating-the-inputs-make_templatepy) writes the inputs for you from
a short description of the buffs and cooldowns that matter.

Choosing inputs is the most important part of the setup. The network can only react to
what it can see, so include everything a good player would look at:

- stacks and remaining duration of relevant buffs and debuffs,
- cooldown remaining and charges of each relevant action,
- resources,
- for actors with cast-while-casting or off-GCD actions: whether the actor is currently
  casting, and how much of the cast is left.

For random procs, `buff.<name>.react_remains` is often a better input than `remains`. It
is the remaining duration once the proc can be reacted to, and 0 before that. It gives
the network the same information a player has, at the same time.

Besides the plain values, give the network the form in which a player would use them: one
input per stack or charge count, such as `(buff.icicles.stack>=3)`, and remaining times
counted in GCDs. The network could work these out from the plain values, but in our tests
it ended up with a worse policy when it had to. `make_template.py` adds them.

If damage depends on events such as a phase where the target takes more damage, give the
network inputs that tell when the next one comes, as a player would know from boss timers.

Rules for expressions:

- Expressions that need a target, such as `debuff.*` or `dot.*`, are evaluated against
  the target of the **first action in the action list**. Make the first action a plain
  single-target spell without `target_if=` or other targeting options.
- An expression that evaluates to NaN stops the sim with an error. Infinite values, such
  as time-to-die on an immortal target, are clamped to ±1,000,000.

### Generating the inputs: make_template.py

Writing all these inputs by hand is tedious, so the script does it in two steps:

```
python ppo_training/make_template.py draft --profile my_actor.simc description.txt
# ... edit description.txt ...
python ppo_training/make_template.py build description.txt my_template.txt
```

`draft` runs a few fights with the profile's action list and writes down which buffs,
debuffs, cooldowns and actions it saw, along with the number of stacks and charges. Things
the action list never mentions are commented out. This is only a starting point: go through
it, delete what does not matter and uncomment what does. It can also be written from
scratch. One line per item:

```
buff fingers_of_frost stacks=2 react     # react: a proc that the player has to notice first
buff thermal_void
debuff freezing stacks=20
cooldown flurry charges=2
resource rage step=20 max=100            # rage, (rage>=20), (rage>=40), ...
prev_gcd flurry ice_lance
casting pyroblast fireball               # is this spell being cast? (for actions during casts)
in_flight meteor
input howl_summon.ready                  # any other expression, used as it is
action flurry,if=cooldown_react
action ice_lance
```

`build` turns it into a template and adds the inputs that every actor needs, such as
`fight_remains` and `spell_haste`. Whether a cooldown is affected by haste does not
matter, because the remaining time is given both in seconds and in GCDs.

### Actions

Each action line is an ordinary APL action, exactly as it would appear in an action
priority list. Action options such as `use_item,slot=trinket1` work.

- **Use one plain action per line.** Each line must create exactly one action. Do not
  use meta-actions such as `call_action_list`, `run_action_list` and `variable`.
- **Conditions are hard constraints.** An `if=` condition on an action line is part of
  that action's usability check. The network can never choose the action while the
  condition is false. This is useful for rules you are certain of, but every condition
  narrows what the trainer can discover, so leave them out when in doubt.
- Leave out actions the actor can never use; they only add noise.

### Waiting: the `nothing` action

The special action `nothing` lets the network deliberately do nothing. What that means
depends on when the network is asked:

- At a **regular decision point**, the actor waits for a short moment, about 0.1 s, and
  then decides again.
- During **off-GCD or cast-while-casting checks**, which simc runs repeatedly while those
  actions are possible, it means "don't use any of them now".

Options are added after a comma, like action options:

| Option | Meaning |
|---|---|
| `ctx=<mask>` | Where this `nothing` can be chosen, as a sum of: `1` regular decisions, `2` off-GCD checks, `4` cast-while-casting checks. For example, `ctx=6` allows it only during off-GCD and cast-while-casting checks. Default: everywhere. |
| `avail=1` | After choosing it during an off-GCD or cast-while-casting check, skip the following checks until the set of usable actions changes, or until the next regular decision. This turns "not now" into "not until something changes", one decision instead of a series of repeated ones. At regular decision points it behaves like a plain `nothing`. |

Rules:

- A template can contain several `nothing` lines with different options. Each one is a
  separate choice for the network. All `nothing` lines must come after all other actions.
- Include `nothing` only when waiting can be the right choice, such as holding an
  off-GCD spell for a better moment. Choosing it at regular decision points wastes time
  early in training, while the policy is still mostly random, so restrict it with
  `ctx=6` unless waiting at regular decision points is genuinely useful.

A typical setup for an actor with off-GCD or cast-while-casting spells:

```
nothing,ctx=6
nothing,ctx=6,avail=1
```

The first skips a single check, for precise timing within a cast. The second holds until
something changes.

### Reusing a policy file as a template

Any policy file, such as a previous run's `policy_final.txt`, also works as a template.
Its offsets, scales and layers are ignored.

## Running the training

### Options

Only `--profile` and `--template` are required. `--help` lists everything; these are the
options you are most likely to need:

| Option | Default | Meaning |
|---|---|---|
| `--simc` | found automatically | Command that runs simc. Options that have to come before the profile, such as `override.spell_data=`, can follow the path, separated by spaces. |
| `--simc-arg` | | Extra simc option placed after the profile, such as `max_time=180` or `raid_events=...`. Repeatable. |
| `--workdir` | `runs/<profile name>` | Output directory for this run. |
| `--decisions` | `40e6` | Length of the training, in decisions to learn from. More gives a slightly better policy. |
| `--minutes` | | Train for this long instead. Evaluations are not counted. |
| `--batch` | `50000:1000000` | Decisions per round at the start and at the end. |
| `--hidden` | `64,64` | Hidden layer sizes of the policy. |
| `--device` | `cpu` | `cuda` runs the network updates on a GPU. |
| `--threads` | all | Threads for simc. |
| `--update-threads` | up to 4 | Threads for the network updates. |
| `--seed` | random | Random seed. Without it, every new run gets a fresh seed, which is printed at startup. |

Learning rates, entropy bonus and the like change over the course of the training, from the
first to the second value of options such as `--lr 3e-3:1e-4`. Exploration comes first and
fine-tuning last, so **a run only gives its best result at the end**. To train longer, start a
new run with more decisions rather than continuing a finished one.

### What the trainer measures by itself

The trainer never reads the profile. Before the first round it lets an untrained policy,
which acts almost at random, play about a thousand fights, and prints what it found:

```
probe: 1012 fights of 300 s with 247 decisions each
  actions with long cooldowns: potion (295 s)
  inputs the policy does not influence: none
  damage trend: from 80.0%: +1.97
  the profile's action list does 241,994 ± 145 DPS
```

- The **range of every input**, saved in `inputs.json`.
- **Actions with long cooldowns**: using them locks them for at least 90 s. They get
  special treatment, see [Saving long cooldowns](#saving-long-cooldowns).
- **Inputs the policy does not influence** and that do not follow the clock, such as a raid
  event at random times, and the **damage trend**, see [How it learns](#how-it-learns).

If the output later says that training starts over without restricting long cooldowns, that is
normal and part of the plan.

A warning appears for actions that were never usable. That usually means a missing talent
or a typo in a condition.

### Reading the output

Each round prints a line like:

```
round   60  40%    137 s  dps 244,488 ± 261  entropy 0.237  kl 0.0018  critic 0.28  [149k decisions, sim 0.8 s, update 2.6 s]
```

- **dps**: mean DPS of this round's fights. It comes from a policy that still explores, so it
  is below what the same policy achieves in an evaluation.
- **entropy**: how random the policy still is. It should fall gradually from about 1 to
  below 0.1, or below 0.2 for actors that often choose between an off-GCD spell and waiting.
  All `nothing` lines count as one action here, because it hardly matters which one is chosen.
- **kl**: how much the policy changed in this round.
- **critic**: how much of the random variation in damage the critic predicts, after the
  trend. Above 0 is good. The maximum is below 1 and depends on the fight, so the
  number cannot be compared between setups.

Every 10 rounds the policy is evaluated without randomness and compared with the
profile's action list. That is the number to watch.

If simc and the trainer ever disagree about the policy's probabilities, training stops
with an error.

### Output files

| File | Contents |
|---|---|
| `policy_final.txt` | The trained policy. |
| `policy_NNNN.txt` | The policy after round `NNNN`, written at every evaluation. |
| `log.csv` | One row of statistics per round. |
| `inputs.json` | Range of every input in the probe. `p` is the result of the test for external inputs: below 0.001, the policy influences the input. |
| `checkpoint.pt` | Complete training state, saved about once per minute. |
| `simc.log` | Output of the last simc run. |
| `policy_training.txt` | What the last round was played with. It can contain temporary restrictions, so do not use it. |

### Stopping and resuming

Press Ctrl+C to stop. Run the same command again and training continues from the last
checkpoint. Profile, template and simc options must be unchanged; the trainer refuses to
mix different setups in one work directory.

### Speed

Most of the time goes into the network updates, not into simc.

- On two CPU cores, a run with the default length takes about 15 minutes for a typical actor.
- Actors with off-GCD or cast-while-casting spells make two to three times as many decisions per
  fight, so the default length covers fewer fights. It was still enough in our test with a fire
  mage; otherwise raise `--decisions`.
- PyTorch gets very slow when its threads compete with other programs for the CPU. If you use
  the computer during training, lower `--threads` and `--update-threads`.
- `--device cuda` roughly halved the time of the later, larger updates in one test. Everything is
  computed in 32-bit floating point, so consumer GPUs are fine.
- The very first run takes longer to start, because Numba compiles parts of the trainer. The
  result is cached.

### Network size

`64,64` is a good default. In tests, `128,128` was not better even in long runs, and every
simc decision becomes more expensive. To check whether a larger network really helps, train both sizes
with several seeds and compare the ranges.

### Is the result as good as it gets?

Two runs with different seeds end up with different policies. For some actors they are equally
good, others have several good strategies that the training rarely leaves once it has settled on
one. In our tests, the seeds of a frost mage differed by about 0.1 % and those of a beast mastery
hunter by up to 0.7 %. If the last bit matters, train several seeds and keep the best policy.

## How it learns

This section is for anyone who wants to check or change the trainer. The code is split into:

| File | Contents |
|---|---|
| `train_ppo.py` | Command line, training loop, PPO update |
| `networks.py` | Networks, the critic's extra inputs, advantage estimation |
| `trend.py` | The expected damage rate over a fight |
| `scarce.py` | Learning when to use actions with long cooldowns |
| `ppo_common.py` | Policy files, running simc, input ranges |
| `read_trajectory.py` | Reader for trajectory files |
| `make_template.py` | Generates the inputs of a policy template |
| `test_trainer.py` | Tests of the building blocks; `python test_trainer.py`, no simc needed |

PPO makes an action more likely if it turned out better than expected. What was expected
comes from a second network, the **critic**, which predicts the damage still to come in the
fight. It is only used in training, so it may see things the policy does not: recent actions and
finely resolved time.

### The damage trend

The damage still to come is huge compared with the difference a single decision makes: for a
20-minute fight, 10,000 times as large or more. A network cannot predict it precisely enough. The
trainer therefore first subtracts what is predictable without looking at the actor: the average
damage rate, and lasting changes of it that it finds in the data. Those can be tied to the time
since the pull, the time left, the fraction of the fight, or an external input. In
`from 80.0%: +1.97`, damage rises by 1.97 times the average rate when 80 % of the fight is over.

The trend only contains things the policy cannot influence, and comes from earlier rounds.
Subtracting it changes the value of all actions equally, so it cannot teach the policy anything
wrong.

### Saving long cooldowns

A policy that starts at random drinks its potion in the first seconds of every fight, never
experiences a saved potion, and never learns that saving it can be better. During the first
60 % of the training, actions with long cooldowns are therefore only usable at rare random
moments, which become more frequent over time. Whether to use one is judged by what happens over
its whole cooldown instead of the next few seconds. The exported policy has no such restriction.

In many fights there is nothing to gain from saving anything. The trainer notices that when the
policy takes nearly every opportunity it gets. It then starts over without the restrictions,
because what the policy has learned around them can be slightly worse. `--no-scarce` skips all
of this.

## Using the trained policy

`policy=` and `trajectory=` are actor options: they apply to the actor defined last
before them. Putting them after the profile on the command line therefore applies them
to that profile's actor.

### Simming with the policy

```
./simc my_actor.simc policy=runs/my_actor/policy_final.txt
```

All the usual options, such as `target_error=`, `html=` and `threads=`, work as normal.
Any `policy_NNNN.txt` from the work directory can be used the same way.

**Do not pass `trajectory=` when evaluating.** With `trajectory=`, simc assumes it is
training and picks actions at random according to the network's scores. Without it,
simc always picks the highest-scoring usable action, which is the policy you want to
evaluate.

### Comparing with the priority list

To compare the policy with the profile's hand-written priority list in a single sim,
copy the actor and attach the policy only to the copy:

```
./simc my_actor.simc copy=my_actor_ppo policy=runs/my_actor/policy_final.txt target_error=0.05
```

Evaluate with the same fight settings (fight style, length and length variance, target
count) that were used for training.

## Caveats

- **The reward is total damage**, including pet damage. Fight setups where the goal is
  something else are not supported yet.
- **Fights must have a predetermined length**, which is simc's default. With `fixed_time=0`
  they end when the target dies, `fight_remains` is only an estimate, and the trainer stops with
  an error.
- **The policy replaces every action list except `precombat`.** The profile must have a
  `default` action list; its contents are discarded. `precombat` still runs as written
  and is not learned.
- **One actor per profile.** The trainer refuses profiles that define several.
- **Input expressions are evaluated against the first action's target**; see [Inputs](#inputs).
- **`iterations`, `target_error`, `deterministic` and `seed` from the profile are ignored**
  during training, because the trainer needs its own values.
- **Outputs set in the profile are rewritten every round.** If the profile sets `html=`,
  `json2=` or similar, simc writes them in every training round. Remove them from the
  training profile; they only cost time.
- **A trained policy is specific to its setup.** It is trained for the profile's gear,
  talents and fight settings, and may perform worse under different ones. Retrain when
  these change significantly.
- **Two potions in a long fight.** When drinking one potion at the pull and another one when it is
  ready again beats a single, well-timed one only in the longest fights, the trainer usually
  settles on the single one in all of them. The loss was about 0.3 % in the case we examined.
- **Learned behaviour can exploit the sim.** When a policy beats the priority list,
  examine where they disagree before concluding the policy found a better strategy. The
  difference may come from a modelling quirk instead.
