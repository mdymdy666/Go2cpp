package main

// 覆盖 select 三件：send / recv（含 comma-ok、无绑定）/ default 命中。
// 每个 select 都构造为同一时刻最多一个就绪分支，输出与 Go 的随机选择无关。
func main() {
	ch := make(chan int, 1)
	ch <- 41
	select {
	case v := <-ch:
		println("recv", v)
	default:
		println("default")
	}

	select {
	case ch <- 7:
		println("send")
	default:
		println("default")
	}

	empty := make(chan int)
	select {
	case <-empty:
		println("recv")
	default:
		println("default-hit")
	}

	// ch 里还留着上一步发送的 7：send 不就绪，recv 必然就绪。
	select {
	case ch <- 100:
		println("send")
	case v, ok := <-ch:
		println("recv", v, ok)
	}

	ch <- 5
	select {
	case <-ch:
		println("discard")
	}

	closed := make(chan int, 1)
	closed <- 3
	close(closed)
	select {
	case v, ok := <-closed:
		println("closed", v, ok)
	}
	select {
	case _, ok := <-closed:
		println("drained", ok)
	}
}
