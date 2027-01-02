"""Networks of the trainer, the critic's extra inputs, and advantage estimation."""

import math

import numpy as np
import torch
import torch.nn as nn
from numba import njit

ILLEGAL = -1e9  # finite stand-in for a logit of -inf: its probability is exactly 0 and gradients stay finite
CHUNK = 65536   # decisions per forward pass when no gradients are needed, to bound memory


def make_mlp(n_in, hidden, n_out, activation):
    layers = []
    for n in hidden:
        linear = nn.Linear(n_in, n)
        nn.init.orthogonal_(linear.weight, math.sqrt(2))
        nn.init.zeros_(linear.bias)
        layers += [linear, activation()]
        n_in = n
    out = nn.Linear(n_in, n_out)
    nn.init.orthogonal_(out.weight, 0.01)  # the first policy is almost uniformly random
    nn.init.zeros_(out.bias)
    return nn.Sequential(*layers, out)


def policy_layers(policy):
    """The layers of a ReLU policy for write_policy."""
    linears = [m for m in policy if isinstance(m, nn.Linear)]
    return [(m.weight.detach().cpu().double().numpy(), m.bias.detach().cpu().double().numpy(),
             "relu" if m is not linears[-1] else "linear") for m in linears]


def masked_log_probs(policy, x, legal):
    return policy(x).masked_fill(~legal, ILLEGAL).log_softmax(dim=-1)


def decision_entropy(log_probs, waiting):
    """Entropy of every decision, with all kinds of waiting (the actions in the mask `waiting`) counted as one action.

    They differ only in when the actor decides again, which hardly matters. Counted separately, they would look like
    a lot of remaining exploration, and the entropy bonus would reward being undecided between them.
    """
    if waiting.sum() > 1:
        log_probs = torch.cat([log_probs[:, ~waiting], log_probs[:, waiting].logsumexp(dim=-1, keepdim=True)], dim=-1)
    return -(log_probs.exp() * log_probs.clamp(min=-50)).sum(dim=-1)


def in_chunks(function, n):
    """Evaluates function(slice) over [0, n) without gradients and concatenates the results."""
    with torch.no_grad():
        return torch.cat([function(slice(i, min(i + CHUNK, n))) for i in range(0, n, CHUNK)])


def change_input_scaling(net, optimizer, offset, scale, new_offset, new_scale):
    """Adapts the first layer to a new scaling of its first len(offset) inputs, so that the outputs do not change."""
    first, n = net[0], len(offset)
    to_tensor = lambda a: torch.as_tensor(a, dtype=first.weight.dtype, device=first.weight.device)
    shift, stretch = to_tensor((new_offset - offset) / scale), to_tensor(new_scale / scale)
    with torch.no_grad():
        first.bias += first.weight[:, :n] @ shift
        first.weight[:, :n] *= stretch
        state = optimizer.state.get(first.weight) if optimizer else None
        if state:  # gradients shrink by as much as the weights grow
            state["exp_avg"][:, :n] /= stretch
            state["exp_avg_sq"][:, :n] /= stretch ** 2


# ---------------------------------------------------------------------------
# Inputs that only the critic sees
# ---------------------------------------------------------------------------
# The critic is not exported, so it can know more than a player: what the actor did recently, and the exact time.
# That explains more of the random variation in damage, which makes the advantages less noisy.

HISTORY_SECONDS = (5.0, 30.0)   # decay times of the action counts
HISTORY_SCALE = (2.0, 8.0)      # brings the counts to a size of about 1
TIME_KNOTS = 24                 # resolution of each of the three time axes


@njit(cache=True)
def _action_history(action, time, last, n_actions, seconds, scale):
    out = np.zeros((len(action), len(seconds) * n_actions), np.float32)
    counts, previous, first = np.zeros((len(seconds), n_actions)), 0.0, True
    for i in range(len(action)):
        if first:
            counts[:] = 0.0
            previous = time[i]
        for k in range(len(seconds)):
            counts[k] *= math.exp(-(time[i] - previous) / seconds[k])
            out[i, k * n_actions:(k + 1) * n_actions] = counts[k] / scale[k]
            counts[k, action[i]] += 1.0
        previous, first = time[i], last[i]
    return out


def action_history(action, time, last, n_actions):
    """For every decision, how often each action was used before it in this fight, with older uses counting less."""
    return _action_history(action, time, last, n_actions, np.array(HISTORY_SECONDS), np.array(HISTORY_SCALE))


def time_basis(position):
    """Piecewise-linear basis on [0, 1]: lets a network resolve time much better than one linear input does."""
    z = np.clip(position, 0, 1) * (TIME_KNOTS - 1)
    knot = np.minimum(z.astype(np.int64), TIME_KNOTS - 2)
    share, rows = (z - knot).astype(np.float32), np.arange(len(z))
    out = np.zeros((len(z), TIME_KNOTS), np.float32)
    out[rows, knot], out[rows, knot + 1] = 1 - share, share
    return out


def critic_extras(action, time, last, length, n_actions, max_time):
    return np.concatenate([action_history(action, time, last, n_actions),
                           (2 * time / max_time - 1).astype(np.float32)[:, None],
                           time_basis(time / max_time),
                           time_basis((length - time) / max_time),
                           time_basis(time / length)], axis=1)


def n_critic_extras(n_actions):
    return len(HISTORY_SECONDS) * n_actions + 1 + 3 * TIME_KNOTS


# ---------------------------------------------------------------------------
# Advantages
# ---------------------------------------------------------------------------

@njit(cache=True)
def gae(reward, value, time, last, seconds):
    """Generalized advantage estimation without discounting (gamma = 1).

    lambda depends on time: the weight of later corrections decays with time constant `seconds`, however many
    decisions are made in between. Every fight really ends, so there is no value after its last decision.
    """
    out, following = np.empty(len(reward)), 0.0
    for i in range(len(reward) - 1, -1, -1):
        if last[i]:
            following = reward[i] - value[i]
        else:
            following = (reward[i] + value[i + 1] - value[i]
                         + math.exp(-(time[i + 1] - time[i]) / seconds) * following)
        out[i] = following
    return out


def returns_to_go(reward, last):
    """Sum of the rewards from every decision to the end of its fight."""
    return gae(reward, np.zeros(len(reward)), np.zeros(len(reward)), last, 1.0)
