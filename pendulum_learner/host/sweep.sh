#!/bin/sh
# Every desktop run behind the write-up's table. Output: ../results/desktop_sweep.txt
cd "$(dirname "$0")"
out=../results/desktop_sweep.txt; mkdir -p ../results; : > $out
for n in 0 0.1 0.5 1 2 5; do for s in 1 2 3; do
  echo "noise $n% seed $s case A flag on  B 4096: $(./desktop_run $s $n | grep RESULT)" >> $out
done; done
for n in 1 5; do for s in 1 2 3; do
  echo "noise $n% seed $s case A flag OFF B 4096: $(NOFLAG=1 ./desktop_run $s $n | grep RESULT)" >> $out
done; done
for c in B C; do for s in 1 2 3; do
  echo "noise 1% seed $s case $c flag on  B 4096: $(./desktop_run $s 1 $c | grep RESULT)" >> $out
done; done
for s in 1 2 3; do
  echo "noise 1% seed $s case A flag on  B 2048: $(./desktop_run_b2048 $s 1 | grep RESULT)" >> $out
done
