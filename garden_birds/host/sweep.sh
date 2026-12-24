#!/bin/sh
# Train, quantise and test the three widths of Table I in the paper, three seeds each.
# Usage: sh sweep.sh <data_dir> <python>
D=$1; PY=$2
for m in 1 0.5 2; do for s in 0 1 2; do
  $PY -u train.py $D $m $s | grep -E "best val|params" | sed "s/^/x$m s$s /"
  $PY -c "import quantize,sys; quantize.main('$D', $m, $s, export=False)" | sed "s/^/x$m s$s /"
  $PY evaluate.py $D $m $s > /dev/null && echo "x$m s$s evaluated"
done; done
echo SWEEP DONE
