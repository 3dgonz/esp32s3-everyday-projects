#!/bin/sh
# Replays the test year through solar_logic.h. Run get_data.py first.
set -e
c++ -O2 -std=c++17 -Wall -o replay replay.cpp
echo "columns: days, % blue mornings; then for each way of choosing: % of the best possible sun, % of days under half"
for what in "flat none" "north none" "west none" "north morning" "north afternoon"; do
  set -- $what
  echo "== roof: $1, shade: $2"
  for city in auckland tauranga wellington christchurch dunedin; do
    [ -f "data/$1_$city.csv" ] && echo "$city $(./replay "data/$1_$city.csv" "$2")"
  done
done
