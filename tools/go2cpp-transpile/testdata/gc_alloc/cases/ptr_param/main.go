package main

// 场景 2：指针传参 —— 参数按 shared_ptr 值传递（计数 +1/-1），
// 但不产生新的堆对象。期望 1 次 new（只有 p 的创建）。

type Counter struct {
	N int
}

func bump(c *Counter, d int) {
	c.N += d
}

func main() {
	p := &Counter{N: 1}
	bump(p, 2)
	bump(p, 3)
	println(p.N)
}
