"""Learning when to use actions with a very long cooldown, such as a potion.

PPO fails at this for two reasons. Random play uses such an action the moment it is ready, so saving it is never tried.
And the price of using it, not having it later, is paid long after the decision, where the advantage estimate no longer
looks. Two measures solve that during the first part of training; the exported policy contains no trace of them.

1. Opportunities. A scarce action is only usable at rare random moments, which become more and more frequent until
   there is no restriction left. Early on, every moment of a fight is therefore tried equally often. The restriction is
   an extra condition in the action line, and simc records the action as unusable while it is not met, so the policy
   update remains exact.
2. Separate decision. The policy is split into two factors,

       pi(action) = pi(a scarce action, or none of them) * pi(action | none of them),

   and the first is judged by advantages that look as far ahead as the action's own lockout. That horizon shrinks to
   the normal one. The second factor always uses the normal horizon, so the long one does not add noise to it.

All this has a price. The policy learns its other decisions, the opener in particular, while the scarce action is not
used in the normal way, and can get stuck with habits that are slightly worse. That is well worth it if saving the action
pays off, and pointless otherwise. So once the policy takes nearly every opportunity it gets, the trainer starts over
without the two measures; see Trainer.start_over().
"""

import numpy as np
import torch

from ppo_common import add_condition
from networks import ILLEGAL

NEVER_SCARCE = ("nothing", "auto_")  # prefixes: waiting is not a spell; auto_attack and auto_shot are started once


def find_scarce(action, usable, time, length, last, names, min_lockout):
    """Finds the actions that are locked for at least min_lockout seconds after most uses.

    Returns {action index: median lockout in seconds}. Looks at the fights of the untrained policy. Uses too close to
    the end of the fight to tell are ignored. Actions that are merely rare, such as random procs, do not count,
    because they cannot be saved for later.
    """
    lockouts = {}
    end_of_fight = np.flatnonzero(last)
    for a, name in enumerate(names):
        uses = np.flatnonzero((action == a) & (length - time >= min_lockout))
        if name.startswith(NEVER_SCARCE) or len(uses) < 10:
            continue
        possible = np.append(np.flatnonzero(usable[:, a]), len(action))
        again = possible[np.searchsorted(possible, uses, side="right")]  # next decision where it is usable
        end = end_of_fight[np.searchsorted(end_of_fight, uses)]          # last decision of the same fight
        lockout = np.where(again <= end, time[np.minimum(again, end)], length[uses]) - time[uses]
        if np.mean(lockout >= min_lockout) >= 0.9:
            lockouts[a] = float(np.median(lockout))
    return lockouts


class ScarceActions:
    def __init__(self, lockouts, mean_length, step_seconds, first_wait):
        """step_seconds: typical time between decisions. first_wait: initial mean wait for an opportunity, as a
        fraction of the lockout."""
        self.horizon = max((min(s, mean_length) for s in lockouts.values()), default=0.0)
        # probability of an opportunity at one decision, at the start of training
        self.chance = {a: min(1.0, step_seconds / (first_wait * min(s, mean_length))) for a, s in lockouts.items()}

    def __bool__(self):
        return bool(self.chance)

    def restrict(self, actions, phase, rng):
        """The action lines with restrictions; phase goes from 0 (rare opportunities) to 1 (always usable)."""
        actions = list(actions)
        for a, chance in self.chance.items():
            # A hash of the time and the fight's length is a different pseudo-random number at every moment of every fight.
            k1, k2 = rng.uniform(50, 500, 2)
            number = f"((time*{k1:.3f}+(time+fight_remains)*{k2:.3f})%%1)"
            actions[a] = add_condition(actions[a], f"{number}<{chance ** (1 - phase):.5f}")
        return actions

    def advantage_seconds(self, phase, normal):
        """Horizon for the scarce decision. It shrinks slowly at first: if it gets short while opportunities are still
        rare, the policy can settle on using the action at the pull."""
        return max(normal, self.horizon * (normal / self.horizon) ** phase ** 2)

    def split(self, legal, action):
        return ScarceSplit(sorted(self.chance), legal, action)


class ScarceSplit:
    """Splits the log probabilities of a batch into the two factors."""

    def __init__(self, scarce, legal, action):
        self.is_scarce = torch.zeros(legal.shape[1], dtype=torch.bool, device=legal.device)
        self.is_scarce[scarce] = True
        self.opportunity = (legal & self.is_scarce).any(dim=1)  # was there anything to decide for the first factor?
        self.taken = self.is_scarce[action]

    def share_taken(self):
        """How many of the opportunities were taken? None if there were too few to tell."""
        taken = self.taken[self.opportunity]
        return float(taken.float().mean()) if len(taken) >= 100 else None

    def factors(self, log_probs, chosen, index):
        """(log pi of the scarce decision, log pi of the choice among the others) for the decisions in `index`.

        log_probs: of all actions; chosen: of the chosen one. The two factors always add up to `chosen`.
        """
        zero = torch.zeros_like(chosen)
        none = log_probs.masked_fill(self.is_scarce, ILLEGAL).logsumexp(dim=-1)  # log pi(none of the scarce actions)
        first = torch.where(self.opportunity[index], torch.where(self.taken[index], chosen, none), zero)
        return first, chosen - first
