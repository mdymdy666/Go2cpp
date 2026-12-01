package main

// M5 循环内批量：循环里创建的 Point 用 pmr arena 线性分配，
// 函数 scope 结束整体释放（trivial struct 不调析构，无泄漏）。
type Point struct {
	X int
	Y int
}

func batch(n int) int {
	total := 0
	for i := 0; i < n; i += 1 {
		p := &Point{X: i, Y: i}
		total += p.X
	}
	return total
}

func main() {
	println(batch(5))
}
