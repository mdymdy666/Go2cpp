package main

// GC 所有权模型 PoC 的对照用例：函数内 &T{}、传参、返回、字段读写。
// 输出与 go run 逐字节一致（println 走 stderr）。

type Counter struct {
	N int
}

type Pair struct {
	Left  int
	Right int
}

func bump(c *Counter, d int) {
	c.N += d
}

func newCounter(start int) *Counter {
	c := &Counter{N: start}
	return c
}

func movePair(p *Pair, dx int, dy int) *Pair {
	p.Left += dx
	p.Right += dy
	return p
}

func sum(c *Counter) int {
	return c.N
}

func main() {
	p := &Counter{N: 1}
	bump(p, 2)
	println(p.N)

	q := newCounter(10)
	bump(q, 5)
	println(q.N)

	pair := &Pair{Left: 1, Right: 2}
	r := movePair(pair, 10, 5)
	println(r.Left, r.Right)
	println(sum(p))

	if q.N > 10 {
		println("big")
	}
}
