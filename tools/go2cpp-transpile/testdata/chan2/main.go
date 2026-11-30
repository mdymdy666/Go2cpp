package main

// 覆盖无缓冲 channel、comma-ok 接收、空白标识符与 bool 输出。
func main() {
	ch := make(chan int)
	go func() {
		ch <- 7
		close(ch)
	}()
	v, ok := <-ch
	println(v, ok)
	_, ok2 := <-ch
	println(ok2)
}
