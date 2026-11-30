package main

// Phase C 收尾：nil channel 在 select 中永不就绪 -> 一定走 default。
func main() {
	var nilCh chan int
	select {
	case <-nilCh:
		println("nil-hit")
	default:
		println("default")
	}
	println("done")
}
