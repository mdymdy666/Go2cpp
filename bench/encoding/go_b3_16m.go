// B3：Go 1.27.1 encoding/base64 16 MiB 5 轮对照（同窗口，taskset -c 5）。
package main

import (
	"encoding/base64"
	"fmt"
	"math"
	"sort"
	"time"
)

var sink uint64

func stats(name string, xs []float64) {
	sort.Float64s(xs)
	var sum float64
	for _, v := range xs {
		sum += v
	}
	mean := sum / float64(len(xs))
	var variance float64
	for _, v := range xs {
		variance += (v - mean) * (v - mean)
	}
	variance /= float64(len(xs))
	fmt.Printf("%-24s median=%.2f min=%.2f CV=%.2f%% samples=", name,
		xs[len(xs)/2], xs[0], 100*math.Sqrt(variance)/mean)
	for _, v := range xs {
		fmt.Printf("%.2f ", v)
	}
	fmt.Println()
}

func main() {
	const n = 16 << 20
	big := make([]byte, n)
	for i := range big {
		big[i] = byte((i*131 + 7) & 0xff)
	}
	enc := make([]byte, base64.StdEncoding.EncodedLen(n))
	dec := make([]byte, base64.StdEncoding.DecodedLen(len(enc)))
	base64.StdEncoding.Encode(enc, big)
	if got, err := base64.StdEncoding.Decode(dec, enc); err != nil || got != n {
		panic("setup decode")
	}
	var encT, decT []float64
	for r := 0; r < 6; r++ {
		start := time.Now()
		base64.StdEncoding.Encode(enc, big)
		mid := time.Now()
		got, err := base64.StdEncoding.Decode(dec, enc)
		end := time.Now()
		if err != nil || got != n {
			panic("decode")
		}
		if r == 0 {
			continue
		}
		encT = append(encT, float64(n)/mid.Sub(start).Seconds()/1048576.0)
		decT = append(decT, float64(n)/end.Sub(mid).Seconds()/1048576.0)
	}
	var encA, decA []float64
	for r := 0; r < 6; r++ {
		start := time.Now()
		out := base64.StdEncoding.EncodeToString(big)
		mid := time.Now()
		back, err := base64.StdEncoding.DecodeString(out)
		end := time.Now()
		if err != nil || len(back) != n {
			panic("decode string")
		}
		sink += uint64(len(out) + len(back))
		if r == 0 {
			continue
		}
		encA = append(encA, float64(n)/mid.Sub(start).Seconds()/1048576.0)
		decA = append(decA, float64(n)/end.Sub(mid).Seconds()/1048576.0)
	}
	stats("encode compute MiB/s", encT)
	stats("decode compute MiB/s", decT)
	stats("encode alloc MiB/s", encA)
	stats("decode alloc MiB/s", decA)
	fmt.Printf("sink=%d\n", sink)
}
