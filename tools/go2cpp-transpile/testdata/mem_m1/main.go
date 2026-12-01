package main

// M1 不逃逸局部值：x/y 只在函数内使用，生成 C++ 栈上值语义，0 分配、0 引用计数。
func main() {
	x := 42
	y := x + 1
	println(x, y)
}
