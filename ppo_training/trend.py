"""The expected damage rate over a fight, found automatically.

Long fights and raid events make the return-to-go huge compared with the differences between actions. The trainer
therefore subtracts an expected damage rate, the trend, from the rewards before the critic sees them:

    rate(t) / average rate = constant + steps in time + steps when an external input crosses a threshold

Steps in time can be on three axes: seconds since the pull, seconds left, and fraction of the fight. External inputs
are policy inputs that the policy's own actions do not influence, such as a raid event being active.

Why this is safe: the trend applied to a batch comes from earlier batches, and none of the quantities it uses depends
on the policy's actions. Subtracting it therefore changes every action's value by the same amount and the best policy
stays the best. If the trend is wrong, learning gets noisier but not biased.

Nothing here knows about the profile; steps are found in the recorded damage alone.
"""

import math

import numpy as np
from numba import njit

from ppo_common import NEVER


# ---------------------------------------------------------------------------
# Regression of damage on the time axes
# ---------------------------------------------------------------------------
# Every time axis is cut into bins. A decision covers the interval from its own time to the next decision, and
# contributes to each bin the number of seconds it spends there. The regression explains the damage of all intervals
# by one rate per bin; its normal equations (gram, moment) are all that has to be kept of a batch.

MIN_DURATION = 1e-3  # seconds; decisions can share a time stamp


@njit(cache=True)
def _overlaps(start, duration, length, max_time, n_time, n_part, bins, seconds):
    """Seconds that one interval spends in each bin. Fills bins and seconds and returns how many were used.

    Bins 0..n_time-1: time since the pull; the next n_time: time left; the last n_part: fraction of the fight.
    """
    used = 0
    duration = max(duration, MIN_DURATION)
    length = length + MIN_DURATION
    end = start + duration
    for axis in range(3):
        if axis == 0:
            a, b, per_second, n, first = start, end, n_time / max_time, n_time, 0
        elif axis == 1:
            a, b, per_second, n, first = length - end, length - start, n_time / max_time, n_time, n_time
        else:
            a, b, per_second, n, first = start, end, n_part / length, n_part, 2 * n_time
        low, high = a * per_second, b * per_second
        i = max(0, int(low))
        while i < high:
            overlap = min(high, i + 1) - max(low, i)
            if overlap > 0:
                bins[used] = first + min(i, n - 1)
                seconds[used] = overlap / per_second
                used += 1
            i += 1
    return used


@njit(cache=True)
def _normal_equations(start, duration, length, damage, active, max_time, n_time, n_part):
    """Weighted least squares of damage on seconds per bin and seconds per active indicator.

    The variance of an interval's damage grows with its duration, hence the weight 1 / duration.
    """
    n_bins, n_ind = 2 * n_time + n_part, active.shape[1]
    n = n_bins + n_ind
    gram, moment, total = np.zeros((n, n)), np.zeros(n), 0.0
    bins, seconds = np.zeros(n + 64, np.int64), np.zeros(n + 64)
    for i in range(len(damage)):
        weight = 1.0 / max(duration[i], MIN_DURATION)
        used = _overlaps(start[i], duration[i], length[i], max_time, n_time, n_part, bins, seconds)
        for a in range(n_ind):
            if active[i, a] != 0:
                bins[used], seconds[used] = n_bins + a, active[i, a]
                used += 1
        total += damage[i] ** 2 * weight
        for p in range(used):
            moment[bins[p]] += seconds[p] * damage[i] * weight
            for q in range(used):
                gram[bins[p], bins[q]] += seconds[p] * seconds[q] * weight
    return gram, moment, total


@njit(cache=True)
def _integrate(start, duration, length, max_time, n_time, n_part, rate):
    """The integral of the rate over every interval."""
    out = np.zeros(len(start))
    bins, seconds = np.zeros(len(rate) + 64, np.int64), np.zeros(len(rate) + 64)
    for i in range(len(start)):
        for p in range(_overlaps(start[i], duration[i], length[i], max_time, n_time, n_part, bins, seconds)):
            out[i] += seconds[p] * rate[bins[p]]
    return out


class Trend:
    """Expected damage rate relative to the average rate. Call update() with every batch and expected() to apply it."""

    BIN_SECONDS = 1.5    # resolution of the two time axes
    PARTS = 400          # resolution of the fraction axis
    MIN_GAIN = 40.0      # a step must reduce the squared error by this many times the noise variance
    MIN_STEP = 0.3       # ... and change the rate by at least this fraction of the average rate
    MIN_LEVEL = 0.1      # a level on a time axis has to last this fraction of a fight. Anything shorter may be the
                         # policy's own cooldown rhythm, which a trend must not follow
    MAX_STEPS = 60
    MEMORY = 0.8         # weight of the older batches, per batch
    SMOOTHING = 0.05     # smallest weight of the newest estimate in the running average of the trend

    def __init__(self, max_time, indicators):
        """max_time: longest fight in seconds. indicators: [(input index, threshold, name)], see external_indicators."""
        self.max_time = max_time
        self.indicators = list(indicators)
        self.n_time = int(math.ceil(max_time / self.BIN_SECONDS))
        self.n_bins = 2 * self.n_time + self.PARTS
        n = self.n_bins + len(self.indicators)
        self.gram, self.moment, self.total, self.count = np.zeros((n, n)), np.zeros(n), 0.0, 0.0
        self.rate = np.zeros(self.n_bins)                      # extra rate in every bin, on top of the average 1
        self.indicator_rate = np.zeros(len(self.indicators))   # extra rate while an indicator is on
        self.updates = 0
        self.steps = []  # description of the latest estimate, for the log

    def active_seconds(self, raw, duration, last):
        """Seconds that each indicator is on during each interval: the mean of its state at both ends, times the duration.

        `last` marks the last decision of every fight, whose interval lasts until the end of the fight.
        """
        seconds = np.zeros((len(duration), len(self.indicators)))
        for a, (column, threshold, _) in enumerate(self.indicators):
            now = (raw[:, column] > threshold).astype(np.float64)
            following = np.where(last, now, np.append(now[1:], 0.0))
            seconds[:, a] = duration * (now + following) / 2
        return seconds

    def expected(self, start, duration, length, active):
        """Expected damage in every interval, in units of the average damage per second."""
        varying = _integrate(start, duration, length, self.max_time, self.n_time, self.PARTS, self.rate)
        return duration + varying + active @ self.indicator_rate

    def update(self, start, duration, length, active, damage):
        """Learns from a batch. damage is in units of the average damage per second."""
        gram, moment, total = _normal_equations(start, duration, length, damage - duration, active,
                                                self.max_time, self.n_time, self.PARTS)
        self.gram = self.MEMORY * self.gram + gram
        self.moment = self.MEMORY * self.moment + moment
        self.total = self.MEMORY * self.total + total
        self.count = self.MEMORY * self.count + len(damage)
        # The estimate can flip between two similar answers from batch to batch. The running average hardly moves
        # then, and real changes arrive slowly enough for the critic network to follow.
        rate, indicator_rate = self._estimate(float(length.mean()))
        self.updates += 1
        weight = max(self.SMOOTHING, 1.0 / self.updates)
        self.rate += weight * (rate - self.rate)
        self.indicator_rate += weight * (indicator_rate - self.indicator_rate)

    def _axes(self, mean_length):
        """(bins of the axis, seconds per bin, format of a position in the log) for the three axes."""
        n, per_bin = self.n_time, self.max_time / self.n_time
        return [(slice(0, n), per_bin, lambda i: f"{i * per_bin:.0f}s"),
                (slice(n, 2 * n), per_bin, lambda i: f"{i * per_bin:.0f}s left"),
                (slice(2 * n, self.n_bins), mean_length / self.PARTS, lambda i: f"{i / self.PARTS:.1%}")]

    def _select_steps(self):
        """Adds the most useful step until none is large and significant. Returns [(column, height)]."""
        # Turn bins into steps: column j of an axis becomes "1 from bin j onwards", the sum of the columns from j on.
        gram, moment = self.gram.copy(), self.moment.copy()
        possible = np.ones(len(moment), dtype=bool)
        for axis, _, _ in self._axes(1.0):
            gram[axis] = np.cumsum(gram[axis][::-1], axis=0)[::-1]
            moment[axis] = np.cumsum(moment[axis][::-1])[::-1]
            possible[axis.start] = False  # a step at the very start of an axis is the constant
        for axis, _, _ in self._axes(1.0):
            gram[:, axis] = np.cumsum(gram[:, axis][:, ::-1], axis=1)[:, ::-1]
        diagonal = np.diag(gram).copy()
        all_seconds = diagonal[0]

        chosen = [0]  # column 0 covers everything, so it is the constant
        while True:
            system = gram[np.ix_(chosen, chosen)] + 1e-9 * all_seconds * np.eye(len(chosen))
            heights = np.linalg.solve(system, moment[chosen])
            correlation = moment - gram[:, chosen] @ heights  # of every column with the remaining error
            # Size of every column once the chosen ones are projected out.
            size = diagonal - np.einsum("ij,ij->j", gram[chosen], np.linalg.solve(system, gram[chosen]))
            noise = max(self.total - heights @ moment[chosen], 1e-9) / max(self.count, 1.0)
            usable = possible & (size > 2e-3 * all_seconds) & (np.abs(correlation) >= self.MIN_STEP * size)
            gain = np.where(usable, correlation ** 2 / np.maximum(size, 1e-9), 0.0)
            best = int(gain.argmax())
            if gain[best] < self.MIN_GAIN * noise or len(chosen) > self.MAX_STEPS:
                return list(zip(chosen, heights))[1:]
            chosen.append(best)

    def _lasting_levels(self, steps, n_bins, seconds_per_bin, mean_length):
        """Turns the steps [(bin, height)] of one axis into levels, and removes levels that are too short or too similar.

        Returns (edges, levels): levels[i] applies from bin edges[i] to edges[i + 1].
        """
        end = min(n_bins, int(round(mean_length / seconds_per_bin)))
        steps = [s for s in sorted(steps) if s[0] < end]
        edges = [0] + [position for position, _ in steps] + [end]
        levels = np.concatenate([[0.0], np.cumsum([height for _, height in steps])]).tolist()
        while len(levels) > 1:
            lasts, jumps = np.diff(edges) * seconds_per_bin, np.abs(np.diff(levels))
            short, small = int(lasts.argmin()), int(jumps.argmin())
            if lasts[short] < self.MIN_LEVEL * mean_length:
                # The more similar neighbour takes over the time of a level that is too short.
                left = short == len(levels) - 1 or (short > 0 and jumps[short - 1] < jumps[short])
                del levels[short], edges[short if left else short + 1]
            elif jumps[small] < self.MIN_STEP:
                share = lasts[small] / (lasts[small] + lasts[small + 1])
                levels[small] = share * levels[small] + (1 - share) * levels[small + 1]
                del levels[small + 1], edges[small + 1]
            else:
                break
        return edges, levels

    def _estimate(self, mean_length):
        """The trend according to the statistics collected so far: (rate per bin, rate per indicator)."""
        rate, indicator_rate = np.zeros(self.n_bins), np.zeros(len(self.indicators))
        found, self.steps = self._select_steps(), []
        for column, height in found:
            if column >= self.n_bins:
                indicator_rate[column - self.n_bins] = height
                self.steps.append(f"{self.indicators[column - self.n_bins][2]}: {height:+.2f}")
        for axis, seconds_per_bin, position in self._axes(mean_length):
            n = axis.stop - axis.start
            on_axis = [(column - axis.start, height) for column, height in found if axis.start <= column < axis.stop]
            edges, levels = self._lasting_levels(on_axis, n, seconds_per_bin, mean_length)
            edges[-1] = n  # the last level also covers the longest fights
            for i, level in enumerate(levels):
                rate[axis.start + edges[i]:axis.start + edges[i + 1]] = level
                if i:
                    self.steps.append(f"from {position(edges[i])}: {level - levels[i - 1]:+.2f}")
        # Choose the constant such that the total expected damage is exactly right.
        elapsed = slice(0, self.n_time)
        expected = self.gram[elapsed] @ np.concatenate([rate, indicator_rate])
        rate[elapsed] += (self.moment[elapsed].sum() - expected.sum()) / self.gram[elapsed, elapsed].sum()
        return rate, indicator_rate

    def describe(self):
        return ", ".join(self.steps) or "flat"


# ---------------------------------------------------------------------------
# Finding external inputs
# ---------------------------------------------------------------------------

@njit(cache=True)
def _knot_equations(knot, position, n_knots, values):
    """Normal equations of a regression on a sum of piecewise-linear functions, one per axis."""
    n, n_axes = knot.shape
    gram, moment = np.zeros((n_knots, n_knots)), np.zeros((n_knots, values.shape[1]))
    k, w = np.zeros(2 * n_axes, np.int64), np.zeros(2 * n_axes)
    for i in range(n):
        for a in range(n_axes):
            k[2 * a], k[2 * a + 1] = knot[i, a], knot[i, a] + 1
            w[2 * a], w[2 * a + 1] = 1 - position[i, a], position[i, a]
        for p in range(2 * n_axes):
            for q in range(2 * n_axes):
                gram[k[p], k[q]] += w[p] * w[q]
            for j in range(values.shape[1]):
                moment[k[p], j] += w[p] * values[i, j]
    return gram, moment


@njit(cache=True)
def _subtract_knots(knot, position, coefficients, values):
    for i in range(len(values)):
        for a in range(knot.shape[1]):
            for j in range(values.shape[1]):
                values[i, j] -= ((1 - position[i, a]) * coefficients[knot[i, a], j]
                                 + position[i, a] * coefficients[knot[i, a] + 1, j])


def _without_clock(start, length, values):
    """values minus their best prediction from time alone: a piecewise-linear function of each of the three axes."""
    clock = np.stack([start, length - start, start / length * length.mean()], axis=1) / Trend.BIN_SECONDS
    knot = clock.astype(np.int64)
    position = clock - knot
    per_axis = knot.max(axis=0) + 2
    knot += np.concatenate([[0], np.cumsum(per_axis)[:-1]])
    gram, moment = _knot_equations(knot, position, int(per_axis.sum()), values)
    gram[np.diag_indices(len(gram))] += 1e-6 * len(values) / len(gram)
    _subtract_knots(knot, position, np.linalg.solve(gram, moment), values)
    return values


def _f_survival(x, d1, d2):
    """P(F > x) for an F distribution (Wilson-Hilferty approximation)."""
    a, b, u = 2 / (9 * d1), 2 / (9 * d2), x ** (1 / 3)
    return 0.5 * math.erfc(((1 - b) * u - (1 - a)) / math.sqrt(b * u * u + a) / math.sqrt(2))


def external_inputs(raw, past_actions, start, length, fight, p_min=1e-3, min_unexplained=0.5):
    """Which inputs does the policy not influence? Returns (mask, p-values).

    Needs fights of the untrained policy, whose actions are random. If the policy influences an input, the input is
    then related to the actions taken before it, compared with other fights at the same time. Each input is tested for
    such a relation with Hotelling's T^2, with one sample per fight because decisions within a fight are not independent.
    past_actions: for every decision, decaying counts of each earlier action.

    The test errs on the safe side: an external input that also changes which actions are available looks influenced
    and is merely not used. Inputs that mostly follow the clock are left out, because steps in time cover them.
    """
    n_inputs, n_fights = raw.shape[1], int(fight[-1]) + 1
    real = np.abs(raw) < NEVER
    values = np.where(real, raw, np.where(real, raw, 0).max(axis=0)).astype(np.float64)
    values = (values - values.mean(axis=0)) / np.maximum(values.std(axis=0), 1e-9)
    past = past_actions[:, past_actions.std(axis=0) > 1e-6].astype(np.float64)
    past /= past.std(axis=0)
    both = _without_clock(start, length, np.concatenate([values, past], axis=1))
    values, past = both[:, :n_inputs], both[:, n_inputs:]

    d = past.shape[1]
    p = np.ones(n_inputs)
    if n_fights <= 2 * d:
        raise ValueError(f"the test needs more than {2 * d} fights, got {n_fights}")
    unexplained = values.std(axis=0)
    for j in np.flatnonzero(unexplained > 0.03):  # the others are constant or a function of time
        relation = np.stack([np.bincount(fight, values[:, j] * past[:, k], n_fights) for k in range(d)], axis=1)
        mean, cov = relation.mean(axis=0), np.cov(relation.T).reshape(d, d)
        cov += 1e-9 * np.eye(d) * np.trace(cov)
        t2 = max(n_fights * mean @ np.linalg.solve(cov, mean), 0.0)
        p[j] = _f_survival(t2 * (n_fights - d) / (d * (n_fights - 1)), d, n_fights - d)
    return (p > p_min) & (unexplained > min_unexplained), p


def external_indicators(raw, external, expressions, max_thresholds=6):
    """Indicators 'input > threshold' for the trend: one for an input with two values, otherwise several quantiles."""
    indicators, seen = [], set()
    for j in np.flatnonzero(external):
        values = np.where(np.abs(raw[:, j]) < NEVER, raw[:, j], np.inf)
        distinct = np.unique(values)
        if len(distinct) == 2:
            thresholds = [distinct.mean()]
        else:
            quantiles = np.quantile(values[values > distinct[0]], np.arange(1, max_thresholds) / max_thresholds,
                                    method="lower")
            thresholds = np.unique(np.append(quantiles, distinct[0]))
        for threshold in thresholds:
            on = values > threshold
            key = hash(on.tobytes())
            if np.isfinite(threshold) and 0 < on.mean() < 1 and key not in seen:
                seen.add(key)
                indicators.append((int(j), float(threshold), f"{expressions[j]}>{threshold:.4g}"))
    return indicators
