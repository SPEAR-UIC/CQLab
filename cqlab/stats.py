"""Paired comparisons over seeds: Student's t, and Holm's correction."""

from __future__ import annotations

import functools
import math


def _beta_fraction(a: float, b: float, x: float) -> float:
    """Continued fraction of the incomplete beta function (Lentz)."""
    tiny = 1e-300
    c, d = 1.0, 1.0 - (a + b) * x / (a + 1.0)
    d = 1.0 / (d if abs(d) > tiny else tiny)
    h = d
    for m in range(1, 300):
        for num in (m * (b - m) * x / ((a + 2 * m - 1) * (a + 2 * m)),
                    -(a + m) * (a + b + m) * x / ((a + 2 * m) * (a + 2 * m + 1))):
            d = 1.0 + num * d
            d = 1.0 / (d if abs(d) > tiny else tiny)
            c = 1.0 + num / c
            c = c if abs(c) > tiny else tiny
            h *= d * c
        if abs(d * c - 1.0) < 1e-14:
            break
    return h


def incomplete_beta(a: float, b: float, x: float) -> float:
    if x <= 0:
        return 0.0
    if x >= 1:
        return 1.0
    front = math.exp(math.lgamma(a + b) - math.lgamma(a) - math.lgamma(b) + a * math.log(x) + b * math.log(1 - x))
    if x < (a + 1) / (a + b + 2):
        return front * _beta_fraction(a, b, x) / a
    return 1.0 - front * _beta_fraction(b, a, 1 - x) / b


def t_two_sided(t: float, df: int) -> float:
    """P(|T| >= |t|) for Student's t."""
    return incomplete_beta(df / 2.0, 0.5, df / (df + t * t)) if math.isfinite(t) else 0.0


@functools.lru_cache(maxsize=20000)
def t_quantile(df: int, confidence: float = 0.95) -> float:
    lo, hi = 0.0, 1e4
    for _ in range(100):
        mid = (lo + hi) / 2
        if t_two_sided(mid, df) > 1 - confidence:
            lo = mid
        else:
            hi = mid
    return (lo + hi) / 2


def widening(n: int) -> float:
    """By how much an interval from n trials is wider than Student's.

    Trials are lopsided: most change little, now and then one changes a lot, and a small sample has
    often not met such a one yet. Of 1,000 trials each, we drew experiments of every size: Student's
    95% interval held the truth 92, 92, 93, 93 and 94 times in a hundred with 3, 5, 12, 20 and 50
    trials. With this factor it did 96 or 97 times, and 97 or 98 times for other scenarios and machines
    (docs/STATISTICS.md)."""
    return 1.0 + 3.0 / n


def paired(differences: list[float]) -> dict:
    """Mean difference with its 95% interval and p-value; None where one seed allows none."""
    n = len(differences)
    mean = sum(differences) / n
    if n < 2:
        return {"mean": mean, "low": None, "high": None, "p": None}
    sd = math.sqrt(sum((d - mean) ** 2 for d in differences) / (n - 1))
    if sd == 0:
        return {"mean": mean, "low": mean, "high": mean, "p": 1.0 if mean == 0 else 0.0}
    error = widening(n) * sd / math.sqrt(n)
    half = t_quantile(n - 1) * error
    return {"mean": mean, "low": mean - half, "high": mean + half, "p": t_two_sided(mean / error, n - 1)}


def holm(p_values: list[float | None]) -> list[float | None]:
    """Adjusted p-values: with many comparisons, some look good by luck alone."""
    order = sorted((p, i) for i, p in enumerate(p_values) if p is not None)
    out: list[float | None] = [None] * len(p_values)
    running = 0.0
    for k, (p, i) in enumerate(order):
        running = max(running, min(1.0, (len(order) - k) * p))
        out[i] = running
    return out


def _power(effect: float, n: int, level: float) -> float:
    """How often a test with n trials finds an effect (in standard deviations), the right way round."""
    return 0.5 * math.erfc(-(effect * math.sqrt(n) / widening(n) - t_quantile(n - 1, 1 - level)) / math.sqrt(2))


def seeds_needed(differences: list[float], level: float = 0.05, power: float = 0.8, most: int = 1000) -> int | None:
    """Trials a fresh test needs to find this difference at this level. None if that is more than `most`, or
    not to be told.

    What these trials show is only roughly the true difference, and where a result is not clear it is more often
    too large than too small. So the chance is averaged over what the true one may be, given these trials; it has to reach
    `power`. Taking the difference as seen, a fresh test succeeded 46 times in a hundred instead of 80; this
    way 92 times (docs/STATISTICS.md)."""
    n = len(differences)
    if n < 3:
        return None
    mean = abs(sum(differences)) / n
    sd = math.sqrt(sum((d - sum(differences) / n) ** 2 for d in differences) / (n - 1))
    if sd == 0 or mean == 0:
        return None
    error = widening(n) * sd / math.sqrt(n)
    steps = [0.3 * k for k in range(-8, 9)]
    weights = [math.exp(-z * z / 2) for z in steps]
    chance = lambda k: sum(w * _power((mean + z * error) / sd, k, level) for z, w in zip(steps, weights)) / sum(weights)
    low, high = 2, most                              # more trials never lower the chance by much: halve the gap
    if chance(high) < power:
        return None
    while high - low > 1:
        middle = (low + high) // 2
        low, high = (low, middle) if chance(middle) >= power else (middle, high)
    return high
