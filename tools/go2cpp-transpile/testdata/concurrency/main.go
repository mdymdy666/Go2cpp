package main

import (
	"context"
	"sync"
	"time"
)

// Phase C：goroutine + WaitGroup + Mutex + RWMutex + Once + context + time.Sleep。
// 不涉及 chan，保证能在当前运行时构建（.build-t267 缺 channel 符号）下链接运行。
func main() {
	var wg sync.WaitGroup
	var mu sync.Mutex
	var rw sync.RWMutex
	var once sync.Once
	total := 0

	for i := 0; i < 4; i++ {
		wg.Add(1)
		go func() {
			mu.Lock()
			total = total + 1
			mu.Unlock()
			wg.Done()
		}()
	}
	wg.Wait()

	once.Do(func() {
		println("once")
	})
	once.Do(func() {
		println("twice")
	})

	rw.RLock()
	println(total)
	rw.RUnlock()

	time.Sleep(time.Millisecond * 1)

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	<-ctx.Done()
	println("canceled")
}
