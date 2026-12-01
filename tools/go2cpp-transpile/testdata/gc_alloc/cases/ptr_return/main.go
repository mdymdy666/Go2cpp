package main

// 场景 3：指针返回 —— 逃逸对象由返回的 shared_ptr 持有。
// newCounter 内 1 次 make_shared，返回只搬移/拷贝计数，不再分配。
// 期望 1 次 new。

type Counter struct {
	N int
}

func newCounter(start int) *Counter {
	c := &Counter{N: start}
	return c
}

func main() {
	q := newCounter(10)
	q.N += 1
	println(q.N)
}
