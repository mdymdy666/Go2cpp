package main

// M2 不逃逸局部复合值：Point 只在函数内按值流转，生成 C++ 值语义，0 分配。
type Point struct {
	X int
	Y int
}

func main() {
	p := Point{X: 1, Y: 2}
	q := Point{X: p.X + 10, Y: p.Y + 10}
	println(p.X, p.Y, q.X, q.Y)
}
