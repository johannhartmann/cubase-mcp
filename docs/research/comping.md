# Native audio comping feasibility (#137)

Cubase Pro 16.0.10.208, Windows x64, 48 kHz. This is a feasibility test.
The public API exposes the native event `vertical` and `priority` values when available.
Neither value alone identifies the audible source. No lane promotion tool is exposed.

## Overlapping sources on one track

Three mono test signals at 333, 777 and 1133 Hz were imported into a disposable
project and placed on one track over [0,6), [1,5) and [2,4) seconds. With lane display
and Clean Up Lanes, the native vertical values changed from 0,0,0 to 2,1,0.
All priorities read -1. Executing Move to Front did not change the rendered winner.

The experiment used a local test build with a temporary native priority setter limited
to these test events. Each measurement used a new six-second solo export, counting
positive zero crossings in the middle half-second of each second (2 Hz resolution).

| Operation | Measured frequency by second (Hz) | Render revision |
|---|---|---|
| Original | 332, 776, 1132, 1132, 776, 332 | `rv_5fa05c5ad171` |
| Set the 777 Hz event to priority 5 | 332, 776, 776, 776, 776, 332 | `rv_6f1e2cd4f329` |
| Undo | 332, 776, 1132, 1132, 776, 332 | `rv_34b20a1f169d` |
| Split at 3 and 2 s, raise only [2,3) to 5 | 332, 776, 776, **776**, 776, 332 | `rv_0856a666cd65` |
| Repeat from original, also set 1133 Hz event to 3 | 332, 776, 776, **1132**, 776, 332 | `rv_5703030c55a3` |
| Undo both splits and priority change | 332, 776, 1132, 1132, 776, 332 | `rv_bf07eb4df5c8` |

The isolated split changed playback **outside** the requested range. The competing
events there still had equal priority. Explicitly ordering both winners restored
the intended sequence. A range operation must account for neighboring intervals,
including ties, then verify the render outside the requested range.

## Open work

Test native cycle-recorded lanes independently of lanes made from imported events.
Establish stable take identity, the host tie-break rule and a way to audition
inactive lanes without lasting changes. Validate source offsets, sample alignment,
handles and fade curves at the joins with sample comparisons. The frequency test
only distinguishes the dominant source away from the cuts. It cannot certify
sample accuracy or exclude quieter doubled audio. Eight vocal takes, listening
judgments, cancellation and macOS remain untested.
