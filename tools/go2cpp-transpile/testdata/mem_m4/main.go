package main

// M4 共享：闭包写捕获必须 shared_ptr（Go 里 x 逃逸到堆、被闭包共享）；
// 只读捕获按值拷贝，不升级 shared_ptr（A2 §3.5 结论）。
func makeCounter() func() int {
	x := 0
	return func() int {
		x += 1
		return x
	}
}

func makeAdder(base int) func(int) int {
	return func(d int) int {
		return base + d
	}
}

func main() {
	next := makeCounter()
	println(next())
	println(next())
	add := makeAdder(10)
	println(add(5))
}
