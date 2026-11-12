#!/bin/bash
set -u
cd "$(dirname "$0")"
for n in 8192 65536 2097152; do
  echo "===== n=$n"
  taskset -c 2 ./soa_bench --n "$n" --rounds 7
done
