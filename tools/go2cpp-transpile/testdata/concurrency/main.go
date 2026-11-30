package main

import (
	"context"
	"sync"
	"time"
)

// Phase C：goroutine + WaitGroup + Mutex + context + time.Sleep 的接口级等价。
// 输出确定（Mutex 保护 total；Wait 之后再打印；cancel 后的 Done 立即完成）。
func main() {
	var wg sync.WaitGroup
	var mu sync.Mutex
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
	println(total)

	time.Sleep(time.Millisecond * 1)

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	<-ctx.Done()
	println("canceled")
}
