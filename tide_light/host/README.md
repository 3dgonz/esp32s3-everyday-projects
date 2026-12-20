# Desktop checks for tide_light

```bash
c++ -std=c++17 -O2 -o check check.cpp     # the sketch's own tide_logic.h
sh get_data.sh                            # LINZ tables and GeoNet gauge readings, about 60 MB
python3 check.py data/linz/*.csv          # against a second implementation in Python
python3 gauge.py data/linz data/gauge     # against the measured sea
```

Needs Python 3.11 or later, no extra packages.

**check.py**, 20-21 December 2026, all 47 LINZ ports we had tables for, 2026 to 2029: 265,373 highs and lows read the same by both, heights between them within 0.1 mm, and 11,255 good-tide spells with start and end inside the one-minute steps used for checking. (`get_data.sh` fetches nine ports and two years, so expect smaller totals.)

The almanac's cosine method is meant for tides that take 5 to 7 hours to rise or fall. 4,672 of the 265,373 gaps fall outside that, nearly all in the Marlborough Sounds, Waihopai (Invercargill), Rangatira Point and Whanganui. Heights between tides are rougher there.

**gauge.py**, 1 January to 19 December 2026, five-minute averages. Each month's middle difference is taken out first, because the gauges' zeros differ from the tables' and two of them wander.

| Gauge | LINZ table | Typical gap | 95% within | Worst | Typical time gap | 95% within |
|---|---|---|---|---|---|---|
| AUCT | Auckland | 0.08 m | 0.22 m | 0.54 m | 7 min | 23 min |
| WLGT | Wellington | 0.07 m | 0.23 m | 0.46 m | 14 min | 40 min |
| TAUT | Tauranga | 0.06 m | 0.16 m | 0.63 m | 7 min | 21 min |
| TPTT | Port Taranaki | 0.08 m | 0.23 m | 0.50 m | 7 min | 22 min |
| NAPT | Napier | 0.07 m | 0.24 m | 0.49 m | 13 min | 38 min |
| OTAT | Port Chalmers | 0.09 m | 0.25 m | 0.50 m | 7 min | 22 min |
| MNKT | Paratutae Island | 0.08 m | 0.24 m | 0.82 m | 9 min | 32 min |
| CPIT | Castlepoint | 0.06 m | 0.20 m | 0.42 m | 8 min | 24 min |
| JBTT | Jackson Bay | 0.07 m | 0.24 m | 0.79 m | 7 min | 18 min |

Gisborne's gauge jumped by several metres during 2026, so it was left out. Tide tables: LINZ, Crown copyright. Gauge readings: GeoNet, CC BY 3.0 NZ.
