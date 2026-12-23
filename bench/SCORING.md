# Shifter race: scoring rules

Fixed before any candidate was built or measured. Calibrated only with the controls (plain delay, naive two-head shifter,
contract breaker) and with artificially damaged ideal outputs (`validate.py`). `score.py` reads the tables below from this file, so the
document and the arithmetic cannot drift apart. `run.sh` prints the sha256 of this file next to the results.

## Principle
Every metric is mapped linearly to 0..1 between a *good* anchor (at or slightly above the measured noise floor) and a *bad* anchor
(clearly audible or useless); clicks are mapped on a logarithmic axis. A case score is the weighted mean of the metrics that exist for
that case. A category is the weighted mean of its case groups. The total is the weighted sum of the categories, 0..100, computed
separately for lowLatency and highQuality with the same weights; only the latency anchors differ.

## Category weights
Order demanded by the brief: naturalness of small corrections, artefacts, formants, large shifts, latency, CPU.

| category | weight |
|---|---|
| natural | 38 |
| artefact | 24 |
| formant | 14 |
| large | 10 |
| latency | 9 |
| cpu | 5 |

## Case groups inside the categories

| category | group | weight | content |
|---|---|---|---|
| natural | small_const | 40 | constant shift +-0.3, +-1, +-2 st, steady and natural (vibrato, jitter, breath) vowels, 4 voices |
| natural | small_phrase | 30 | sung phrase with a simulated corrector at 0, 20, 100 ms retune time |
| natural | small_real | 15 | real singing, +-1, +-2 st and 20 ms correction |
| natural | unity | 15 | ratio 1: null test on vowels, phrases, unvoiced, real singing |
| artefact | stress | 60 | realistic control lag, wrong f0 (octaves, fifths, drop-outs), ratio jumps, voicing toggles, unvoiced with ratio != 1 |
| artefact | space | 25 | reverberant and stereo doubled phrases |
| artefact | real_stress | 15 | real singing, instant retune, realistic lag |
| formant | formant | 100 | formantRatio 0.8 and 1.25 at unity pitch, formantRatio = ratio at +-2, +-5 st |
| large | large | 100 | +-5, +-12 st |

## Metric weights per kind of case

| metric | shift | artefact | formant | unity |
|---|---|---|---|---|
| pitch | 12 | 4 | 5 | 0 |
| p95 | 8 | 6 | 0 | 0 |
| jit | 10 | 6 | 5 | 0 |
| gross | 5 | 8 | 0 | 0 |
| resid | 20 | 14 | 12 | 0 |
| form | 12 | 0 | 50 | 0 |
| mel | 12 | 14 | 15 | 10 |
| clicks | 10 | 28 | 5 | 15 |
| rough | 5 | 5 | 3 | 0 |
| crest | 3 | 0 | 0 | 0 |
| hf | 3 | 3 | 5 | 10 |
| lvl | 0 | 12 | 0 | 5 |
| ild | 0 | 8 | 0 | 0 |
| icc | 0 | 8 | 0 | 0 |
| null | 0 | 0 | 0 | 60 |

## Anchors

| metric | good | bad | unit and meaning |
|---|---|---|---|
| pitch | 1 | 12 | cents, absolute median deviation of the output from f0*ratio |
| p95 | 3 | 30 | cents, 95th percentile of the deviation |
| jit | 1 | 10 | cents rms, period-to-period jitter added to that of the ideal output |
| gross | 0 | 0.2 | share of periods more than 50 cents off |
| resid | -38 | -20 | dB, added inharmonic energy relative to the harmonics, 0-5 kHz |
| form | 1 | 5 | dB rms, level error of the harmonics 0.1-5 kHz (= true envelope error) |
| mel | 0.8 | 4.5 | dB, mean log-mel distance to the ideal output |
| clicks | 2 | 80 | summed dB/s of bursts above both input and ideal output; logarithmic |
| rough | 0.1 | 1.5 | dB rms, added level fluctuation from period to period |
| crest | 0.2 | 2 | dB, crest factor error |
| hf | 0.5 | 6 | dB, mean level error of 5-8, 8-12, 12-16 kHz |
| lvl | 0.5 | 6 | dB, 95th percentile of the 20 ms level error |
| ild | 0.2 | 4 | dB, error of the level difference between the channels |
| icc | 0.01 | 0.3 | error of the complex inter-channel coherence |
| null | -60 | -10 | dB, residue against the delayed input |

A metric that cannot be measured because the output is broken gets its bad value. A crashed job scores 0 for that case.
Gate: when the median pitch error of a case exceeds 50 cents, the note is wrong and the case scores 0, however clean it sounds.

History: the gate and tighter bad anchors were added after the first run of the *controls* had shown that a shifter that does nothing
still collected 62 points and the naive one 72. At that time no candidate had been built or measured by the referee.

## Latency
Score 1 at or below `good`, 0.7 at the goal, 0 at the limit, linear in between; mean of soprano, altoTenor, lowMale at 48 kHz.
- lowLatency: goal 10 ms for altoTenor, scaled with the lowest period of the range (6 ms soprano, 10 ms altoTenor, 16 ms lowMale);
  good = 0.6 x goal; limit = 1.5 periods of the lowest note + 3 ms.
- highQuality: good 20 ms, goal 40 ms, limit 70 ms for every voice.

## CPU
Stereo, 48 kHz, 64-sample blocks, minimum of five runs per block. 60 % for the mean load (1 at 1 %, 0 at 10 % of a core), 40 % for the 99.9th
percentile of the block load (1 at 5 %, 0 at 50 %). Mean of three voices.

## Knock-outs (total = 0, reason printed)
- NaN or Inf in any output; a crash or time-out in any job; any heap call inside process().
- Timing contract: latencySamples() changes while running; at unity the output is more than 0.5 ms away from the announced latency;
  under a 4 Hz ratio modulation the pitch trajectory is more than 8 ms away from the announced time; block-partition dependence above -40 dB.

## Deductions (points from the total)
- 2: output depends on the block partitioning, on aliasing or on the history before reset() by more than -100 dB (once).
- 2: a lowLatency latency above its hard limit, a highQuality latency above 40 ms for altoTenor (each mode for itself).
- 1: output peak above 4.0 for full-scale input under frantic controls.

## Robustness statement
`score.py` repeats the ranking with 1000 random weight sets (each category, group and metric weight multiplied by a log-normal factor, sigma 0.5), with
each category left out, with equal category weights, and with 500 bootstrap resamples of the cases. The winner's share of wins is reported.
A lead that survives less than 90 % of these is reported as a tie.
