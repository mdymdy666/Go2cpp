package main

// 场景 1：函数内 &Counter{} —— 一次堆对象创建。
// 期望 -gc-model 生成 1 次 make_shared（= 1 次 operator new）。

type Counter struct {
	N int
}

func main() {
	p := &Counter{N: 1}
	println(p.N)
}
