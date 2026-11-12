#!/bin/bash
set -u
cd "$(dirname "$0")"
OUT=/tmp/soa_cache
mkdir -p "$OUT"
for n in 65536 2097152; do
  for op in none aos_add soa_add aos_fieldsum soa_fieldsum soa_fieldsum_avx2 aos_gather soa_gather; do
    for rep in 1 2 3; do
      taskset -c 2 perf stat -e cache-misses,cache-references,instructions,cycles -x, \
        -o "$OUT/${op}_${n}_${rep}.csv" \
        ./cache_probe --op "$op" --n "$n" --rounds 5 > /dev/null 2>&1
    done
  done
done
echo "==== summary (median of 3) ===="
for n in 65536 2097152; do
  for op in none aos_add soa_add aos_fieldsum soa_fieldsum soa_fieldsum_avx2 aos_gather soa_gather; do
    echo "-- n=$n op=$op"
    grep -h . "$OUT/${op}_${n}_"*.csv | sort -t, -k1,1
  done
done
