package main

// Phase C：函数参数 chan 可能为 nil；生成代码必须带 nil 守卫。
// make 直接产生的 chan 静态非 nil，不插守卫。
func drain(ch chan int) {
	<-ch
}

func main() {
	ch := make(chan int, 1)
	ch <- 1
	drain(ch)
}
