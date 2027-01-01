## Float models, mean over 5 seeds x 4 pumps

### 6 dB

| encoder | AUC | recall / false alarms (ours: 1.5 x max) | recall / false alarms (eq. 4: 95th pct) | acc, fixed 0.7 | acc, continual (ours) |
|---|---|---|---|---|---|
| paper's loss as written | 0.500 | 0% / 0.0% | 0% / 0.0% | 50.0% | 50.0% |
| fixed (Deep SVDD) | 0.740 | 40% / 0.5% | 57% / 13.2% | 59.4% | 64.7% |
| fixed, pump not in training | 0.728 | 38% / 0.5% | 62% / 23.9% | 60.3% | 63.6% |
| untrained network | 0.759 | 13% / 0.1% | 24% / 2.4% | 62.4% | 53.4% |
| no network (raw features) | 0.775 | 26% / 0.3% | 27% / 2.1% | 50.0% | 57.9% |

### 0 dB

| encoder | AUC | recall / false alarms (ours: 1.5 x max) | recall / false alarms (eq. 4: 95th pct) | acc, fixed 0.7 | acc, continual (ours) |
|---|---|---|---|---|---|
| paper's loss as written | 0.500 | 0% / 0.0% | 0% / 0.0% | 50.0% | 50.0% |
| fixed (Deep SVDD) | 0.735 | 30% / 1.3% | 51% / 12.3% | 55.7% | 60.7% |
| fixed, pump not in training | 0.715 | 27% / 1.3% | 52% / 15.9% | 56.6% | 58.2% |
| untrained network | 0.729 | 8% / 0.0% | 26% / 4.0% | 60.1% | 51.6% |
| no network (raw features) | 0.762 | 18% / 1.4% | 30% / 4.5% | 50.0% | 55.0% |

### -6 dB

| encoder | AUC | recall / false alarms (ours: 1.5 x max) | recall / false alarms (eq. 4: 95th pct) | acc, fixed 0.7 | acc, continual (ours) |
|---|---|---|---|---|---|
| paper's loss as written | 0.500 | 0% / 0.0% | 0% / 0.0% | 50.0% | 50.0% |
| fixed (Deep SVDD) | 0.708 | 22% / 2.0% | 41% / 9.4% | 50.4% | 56.5% |
| fixed, pump not in training | 0.659 | 22% / 3.2% | 39% / 13.7% | 50.6% | 57.1% |
| untrained network | 0.586 | 2% / 0.7% | 22% / 14.3% | 53.9% | 50.5% |
| no network (raw features) | 0.608 | 6% / 2.3% | 17% / 12.0% | 50.0% | 50.9% |

## Per pump, fixed (Deep SVDD), float, AUC mean (min-max) over 5 seeds

| pump | 6 dB | 0 dB | -6 dB | 6 dB recall / false alarms (ours) |
|---|---|---|---|---|
| 00 | 0.915 (0.79-0.96) | 0.847 (0.75-0.90) | 0.811 (0.78-0.85) | 71% / 0.4% |
| 02 | 0.759 (0.69-0.87) | 0.799 (0.75-0.84) | 0.773 (0.64-0.83) | 37% / 1.6% |
| 04 | 0.534 (0.37-0.70) | 0.565 (0.48-0.66) | 0.584 (0.56-0.62) | 1% / 0.0% |
| 06 | 0.754 (0.74-0.77) | 0.730 (0.66-0.79) | 0.663 (0.45-0.77) | 38% / 0.0% |

## int8 (the board's numbers, via msm_host) against float, seed 0

| encoder | SNR | pump | AUC float | AUC int8 | same decisions (ours) |
|---|---|---|---|---|---|
| paper | 6 | 00 | 0.500 | 0.500 | yes |
| svdd | 6 | 00 | 0.958 | 0.958 | no: 106/0 vs 104/0 |
| lopo | 6 | 00 | 0.952 | 0.953 | no: 110/0 vs 119/4 |
| paper | 6 | 02 | 0.500 | 0.500 | yes |
| svdd | 6 | 02 | 0.874 | 0.871 | yes |
| lopo | 6 | 02 | 0.689 | 0.687 | yes |
| paper | 6 | 04 | 0.500 | 0.500 | yes |
| svdd | 6 | 04 | 0.698 | 0.696 | yes |
| lopo | 6 | 04 | 0.567 | 0.576 | yes |
| paper | 6 | 06 | 0.500 | 0.500 | yes |
| svdd | 6 | 06 | 0.739 | 0.735 | no: 61/0 vs 50/0 |
| lopo | 6 | 06 | 0.818 | 0.820 | no: 47/0 vs 31/0 |
| paper | 0 | 00 | 0.500 | 0.500 | yes |
| svdd | 0 | 00 | 0.898 | 0.897 | no: 71/2 vs 64/2 |
| lopo | 0 | 00 | 0.863 | 0.856 | no: 53/2 vs 44/2 |
| paper | 0 | 02 | 0.500 | 0.500 | yes |
| svdd | 0 | 02 | 0.844 | 0.837 | yes |
| lopo | 0 | 02 | 0.781 | 0.780 | yes |
| paper | 0 | 04 | 0.500 | 0.500 | yes |
| svdd | 0 | 04 | 0.663 | 0.652 | yes |
| lopo | 0 | 04 | 0.610 | 0.608 | yes |
| paper | 0 | 06 | 0.500 | 0.500 | yes |
| svdd | 0 | 06 | 0.775 | 0.774 | no: 33/0 vs 32/0 |
| lopo | 0 | 06 | 0.798 | 0.797 | no: 37/2 vs 36/2 |
| paper | -6 | 00 | 0.500 | 0.500 | yes |
| svdd | -6 | 00 | 0.824 | 0.818 | no: 50/4 vs 44/2 |
| lopo | -6 | 00 | 0.774 | 0.756 | no: 50/8 vs 30/8 |
| paper | -6 | 02 | 0.500 | 0.500 | yes |
| svdd | -6 | 02 | 0.645 | 0.646 | no: 20/3 vs 16/3 |
| lopo | -6 | 02 | 0.638 | 0.622 | no: 29/4 vs 17/4 |
| paper | -6 | 04 | 0.500 | 0.500 | yes |
| svdd | -6 | 04 | 0.560 | 0.552 | no: 5/1 vs 4/1 |
| lopo | -6 | 04 | 0.570 | 0.550 | yes |
| paper | -6 | 06 | 0.500 | 0.500 | yes |
| svdd | -6 | 06 | 0.758 | 0.755 | yes |
| lopo | -6 | 06 | 0.668 | 0.666 | no: 39/16 vs 37/16 |

## Distance scale (median distance of training windows to their centroid)

- paper's loss as written: 2.28e-05
- fixed (Deep SVDD): 0.066
- fixed, pump not in training: 0.076
- untrained network: 0.697
- no network (raw features): 25.9
