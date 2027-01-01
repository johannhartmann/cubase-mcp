# SPDX-License-Identifier: Apache-2.0
"""Propose conservative, common quiet windows in aligned Cubase event prints."""
import argparse
import json
import math
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "cubase-listening/scripts"))
from listen import read_wav  # noqa: E402


def measure(samples, hop, open_db, close_db, ceiling):
    levels = []
    for i in range(0, len(samples), hop):
        block = samples[i:i+hop]
        energy = sum(x*x for x in block) / len(block)
        if not math.isfinite(energy):
            raise ValueError("invalid sample")
        levels.append(10 * math.log10(max(1e-14, energy)))
    # A quiet channel cannot cancel a pickup on another channel. Estimate
    # floor locally from low-energy frames, independently of any later peak.
    floors, activity = [], []
    active = True
    for i, level in enumerate(levels):
        window = sorted(levels[max(0, i-200):i+201])
        floor = window[len(window)//10]
        floors.append(floor)
        threshold = min(ceiling, floor + (close_db if active else open_db))
        active = level > threshold
        activity.append(active)
    return floors, activity


def propose(channels, rate, start=0, attenuation=18, lead_ms=90, release_ms=150,
            minimum_ms=180, open_db=6, close_db=3, ceiling=-50, protect=(), done=()):
    if not channels or not channels[0] or len({len(c) for c in channels}) != 1:
        raise ValueError("need aligned nonempty channels of equal length")
    settings = (attenuation, lead_ms, release_ms, minimum_ms, open_db, close_db, ceiling)
    if not all(map(math.isfinite, settings)) or not (0 < attenuation <= 120 and 0 <= close_db < open_db
            and min(lead_ms, release_ms) >= 0 and minimum_ms >= 10 and ceiling < 0 and start >= 0 and rate > 0):
        raise ValueError("invalid thresholds, duration or origin")
    hop = max(1, round(rate / 100))
    measured = [measure(c, hop, open_db, close_db, ceiling) for c in channels]
    active = [any(row) for row in zip(*(m[1] for m in measured))]
    regions, skipped = [], []
    end = start + len(channels[0])
    # Silence alone and steady material with no surrounding activity are
    # ambiguous. Protect trailing tails and leading room tone by default.
    i = 0
    while i < len(active):
        if active[i]:
            i += 1
            continue
        j = i + 1
        while j < len(active) and not active[j]:
            j += 1
        a, b = start + i*hop, min(end, start + j*hop)
        left = a + round(rate * release_ms / 1000)
        right = b - round(rate * lead_ms / 1000)
        reason = None
        if not i or j == len(active):
            reason = "unbounded quiet passage"
        elif right - left < round(rate * minimum_ms / 1000):
            reason = "short after padding"
        elif any(left < y and right > x for x, y in protect):
            reason = "protected"
        elif any(left < y and right > x for x, y in done):
            reason = "already treated"
        if reason:
            skipped.append(dict(start=a, end=b, reason=reason))
        else:
            regions.append(dict(start=left, end=right, gain_db=-attenuation))
        i = j
    return dict(sample_rate=rate, start=start, end=end, regions=regions, skipped=skipped,
                floor_dbfs_by_second=[[round(v, 2) for v in m[0][::100]] for m in measured])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("files", nargs="+", type=Path)
    parser.add_argument("--start", required=True, type=int, help="first project frame of all prints")
    for option, default in (("attenuation", 18), ("lead-ms", 90), ("release-ms", 150), ("minimum-ms", 180),
                            ("open-db", 6), ("close-db", 3), ("ceiling", -50)):
        parser.add_argument("--" + option, type=float, default=default)
    for option in ("protect", "done"):
        parser.add_argument("--" + option, nargs=2, action="append", type=int, default=[], metavar=("START", "END"))
    args = vars(parser.parse_args())
    prints = [read_wav(str(p)) for p in args.pop("files")]
    if len({r for r, _ in prints}) != 1:
        parser.error("linked prints must have the same rate")
    if any(a < 0 or a >= b for a, b in args["protect"] + args["done"]):
        parser.error("invalid protected or completed interval")
    print(json.dumps(propose([c for _, channels in prints for c in channels], prints[0][0], **args)))


if __name__ == "__main__":
    main()
