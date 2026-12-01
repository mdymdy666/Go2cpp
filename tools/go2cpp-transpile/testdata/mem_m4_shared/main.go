package main

// M4 共享写捕获（回归用例）：inc 与 inc2 是两个闭包，写同一个 x。
// Go 的 -m -m 报 capturing by ref: x (addr=false assign=true) 与
// moved to heap: x，即两个闭包共享同一堆变量。
// C++ 用 make_shared<int64> 装箱一次，两个 lambda 各值捕获 shared_ptr（拷贝），
// 指向同一对象，因此任一闭包的写对另一个可见。
func main() {
	x := 0
	inc := func() { x += 1 }
	inc2 := func() { x += 10 }
	inc()
	inc2()
	inc()
	println(x)
	get := func() int { return x }
	println(get())
}
