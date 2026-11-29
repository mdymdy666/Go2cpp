// Go channel 对照基准（5 维，供 concurrency 模块 ⑮ 工业对照）。
// 运行：go run bench/concurrency/bench_channel_batch.go
// 输出：每维 5 轮中位 ns/op；与 C++ bench_channel_batch_ring 同窗口跑。
package main

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

const rounds = 5

func median(xs []float64) float64 {
	sort.Float64s(xs)
	return xs[len(xs)/2]
}

func run(name string, fn func(int) float64, n int) {
	samples := make([]float64, 0, rounds)
	for i := 0; i < rounds; i++ {
		samples = append(samples, fn(n))
	}
	fmt.Printf("DIM %-14s %10.2f ns/op median=%.2f min=%.2f\n",
		name, median(samples), median(samples), samples[0])
}

func buffered(cap, n int) float64 {
	ch := make(chan int, cap)
	var wg sync.WaitGroup
	wg.Add(2)
	start := time.Now()
	go func() {
		defer wg.Done()
		for i := 0; i < n; i++ {
			ch <- i
		}
		close(ch)
	}()
	go func() {
		defer wg.Done()
		for range ch {
		}
	}()
	wg.Wait()
	return float64(time.Since(start).Nanoseconds()) / float64(n)
}

func unbuffered(n int) float64 {
	ch := make(chan int)
	var wg sync.WaitGroup
	wg.Add(2)
	start := time.Now()
	go func() {
		defer wg.Done()
		for i := 0; i < n; i++ {
			ch <- i
		}
		close(ch)
	}()
	go func() {
		defer wg.Done()
		for range ch {
		}
	}()
	wg.Wait()
	return float64(time.Since(start).Nanoseconds()) / float64(n)
}

func selectTwo(n int) float64 {
	a := make(chan int, 1)
	b := make(chan int, 1)
	sum := 0
	start := time.Now()
	for i := 0; i < n; i++ {
		if i%2 == 0 {
			a <- 1
		} else {
			b <- 1
		}
		select {
		case v := <-a:
			sum += v
		case v := <-b:
			sum += v
		}
	}
	_ = sum
	return float64(time.Since(start).Nanoseconds()) / float64(n)
}

func selectFour(n int) float64 {
	var chans [4]chan int
	for i := range chans {
		chans[i] = make(chan int, 1)
	}
	sum := 0
	start := time.Now()
	for i := 0; i < n; i++ {
		chans[i%4] <- 1
		select {
		case v := <-chans[0]:
			sum += v
		case v := <-chans[1]:
			sum += v
		case v := <-chans[2]:
			sum += v
		case v := <-chans[3]:
			sum += v
		}
	}
	_ = sum
	return float64(time.Since(start).Nanoseconds()) / float64(n)
}

func closeDrain(n int) float64 {
	total := 0
	start := time.Now()
	for r := 0; r < n; r++ {
		ch := make(chan int, 8)
		for i := 0; i < 8; i++ {
			ch <- i
		}
		close(ch)
		for range ch {
			total++
		}
	}
	_ = total
	return float64(time.Since(start).Nanoseconds()) / float64(n*8)
}

func main() {
	run("cap64_1p1c", func(n int) float64 { return buffered(64, n) }, 1_000_000)
	run("cap1024_1p1c", func(n int) float64 { return buffered(1024, n) }, 1_000_000)
	run("cap0_1p1c", unbuffered, 100_000)
	run("select2", selectTwo, 100_000)
	run("select4", selectFour, 100_000)
	run("close_drain8", closeDrain, 100_000)
}
