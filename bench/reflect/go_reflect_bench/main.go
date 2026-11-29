// Go reflect 工业基线：与 C++ reflect 的 5 维同机对拍（bench/reflect/bench_reflect_r9）。
//
// 运行：
//
//	cd bench/reflect/go_reflect_bench && go run main.go
//
// 口径：1e6 次/轮 × 5 轮取中位；ns/op 已除以每轮操作数。字段布局与
// C++ 侧 R9Message 一致（8 字段：uint64/int32/int32/uint32/string/float64/bool/[]byte）。
package main

import (
	"fmt"
	"reflect"
	"sort"
	"time"
	"unsafe"
)

type R9Message struct {
	PlayerID uint64
	X        int32
	Y        int32
	HP       uint32
	Name     string
	Score    float64
	Alive    bool
	Blob     []byte
}

var sink uint64
var names = []string{"PlayerID", "X", "Y", "HP", "Name", "Score", "Alive", "Blob"}

func median(samples []float64) float64 {
	sort.Float64s(samples)
	return samples[len(samples)/2]
}

func cv(samples []float64) float64 {
	var sum float64
	for _, v := range samples {
		sum += v
	}
	mean := sum / float64(len(samples))
	var variance float64
	for _, v := range samples {
		variance += (v - mean) * (v - mean)
	}
	variance /= float64(len(samples))
	return (sqrt(variance) / mean) * 100
}

func sqrt(x float64) float64 {
	if x <= 0 {
		return 0
	}
	z := x
	for i := 0; i < 32; i++ {
		z = (z + x/z) / 2
	}
	return z
}

const iterations = 1_000_000

func main() {
	t := reflect.TypeOf(R9Message{})
	v := reflect.ValueOf(R9Message{PlayerID: 7, X: 1, Y: 2, HP: 3, Name: "bench", Score: 4.5, Alive: true, Blob: []byte{1, 2, 3}})
	fmt.Printf("[meta] fields=%d sizeof(StructField)=%d metadata_bytes=%d\n",
		t.NumField(), unsafe.Sizeof(reflect.StructField{}), int(unsafe.Sizeof(reflect.StructField{}))*t.NumField())

	// dim1: 运行期字段枚举（NumField + Field(i)）。
	var enumSamples []float64
	for round := 0; round < 5; round++ {
		start := time.Now()
		var sum uint64
		for i := 0; i < iterations; i++ {
			for j := 0; j < t.NumField(); j++ {
				f := t.Field(j)
				sum += uint64(f.Offset)
			}
		}
		elapsed := time.Since(start).Nanoseconds()
		sink += sum
		enumSamples = append(enumSamples, float64(elapsed)/float64(iterations*8))
	}
	fmt.Printf("[dim1] enum=%.3f ns/field\n", median(enumSamples))

	// dim2: 按名查找（FieldByName，线性 + 名字比较）。
	var lookupSamples []float64
	for round := 0; round < 5; round++ {
		start := time.Now()
		var sum uint64
		for i := 0; i < iterations; i++ {
			f, ok := t.FieldByName(names[i&7])
			if ok {
				sum += uint64(f.Offset)
			}
		}
		elapsed := time.Since(start).Nanoseconds()
		sink += sum
		lookupSamples = append(lookupSamples, float64(elapsed)/float64(iterations))
	}
	fmt.Printf("[dim2] lookup=%.3f ns/op\n", median(lookupSamples))

	// dim3: 元数据读取（Offset + len(Name) + Kind）。
	var metaSamples []float64
	for round := 0; round < 5; round++ {
		start := time.Now()
		var sum uint64
		for i := 0; i < iterations; i++ {
			f := t.Field(i & 7)
			sum += uint64(f.Offset) + uint64(len(f.Name)) + uint64(f.Type.Kind())
		}
		elapsed := time.Since(start).Nanoseconds()
		sink += sum
		metaSamples = append(metaSamples, float64(elapsed)/float64(iterations))
	}
	fmt.Printf("[dim3] metadata=%.3f ns/op\n", median(metaSamples))

	// dim4: 单字段值访问（Value.Field + Int/Uint）。
	var valueSamples []float64
	for round := 0; round < 5; round++ {
		start := time.Now()
		var sum uint64
		for i := 0; i < iterations; i++ {
			field := v.Field(int(i & 1))
			if field.Kind() == reflect.Uint64 {
				sum += field.Uint()
			} else {
				sum += uint64(field.Int())
			}
		}
		elapsed := time.Since(start).Nanoseconds()
		sink += sum
		valueSamples = append(valueSamples, float64(elapsed)/float64(iterations))
	}
	fmt.Printf("[dim4] value=%.3f ns/op\n", median(valueSamples))

	// dim5: 类型名字（惰性 string 视图，无哈希 id）。
	var nameSamples []float64
	for round := 0; round < 5; round++ {
		start := time.Now()
		var sum uint64
		for i := 0; i < iterations; i++ {
			sum += uint64(len(t.Name()))
		}
		elapsed := time.Since(start).Nanoseconds()
		sink += sum
		nameSamples = append(nameSamples, float64(elapsed)/float64(iterations))
	}
	fmt.Printf("[dim5] name=%.3f ns/op\n", median(nameSamples))

	fmt.Printf("[cv] enum=%.2f%% lookup=%.2f%% metadata=%.2f%% value=%.2f%% name=%.2f%%\n",
		cv(enumSamples), cv(lookupSamples), cv(metaSamples), cv(valueSamples), cv(nameSamples))
	fmt.Printf("[sink] %d\n", sink)
}
