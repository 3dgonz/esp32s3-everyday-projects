#!/bin/sh
# Fetches LINZ tide tables and GeoNet gauge readings into ./data for check.py and gauge.py. About 60 MB.
mkdir -p data/linz data/gauge
for p in "Auckland" "Wellington" "Tauranga" "Port Taranaki" "Napier" "Port Chalmers" "Paratutae Island" "Castlepoint" "Jackson Bay"; do
  for y in 2026 2027; do
    u=$(echo "$p" | sed 's/ /%20/g')
    curl -sf "https://static.charts.linz.govt.nz/tide-tables/maj-ports/csv/$u%20$y.csv" -o "data/linz/$(echo "$p" | tr ' ' _)_$y.csv"
  done
done
for s in AUCT WLGT TAUT TPTT NAPT OTAT MNKT CPIT JBTT; do
  for m in 01-31 02-28 03-31 04-30 05-31 06-30 07-31 08-31 09-30 10-31 11-30 12-19; do echo "$s ${m%-*} $m"; done
done | xargs -P 4 -L 1 sh -c 'curl -sf --retry 3 "https://tilde.geonet.org.nz/v4/data/coastal/$0/water-height/40/15s/nil/2026-$1-01/2026-$2?aggregationPeriod=5m&aggregationFunction=mean" -o data/gauge/$0_$1.json'
