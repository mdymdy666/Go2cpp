package main

// M3 逃逸单所有者：new(T) / &T{} 生成 unique_ptr；赋给 struct 字段后该变量不再使用，
// 生成 std::move 把所有权移入父对象（unique_ptr 字段）。
type Point struct {
	X int
	Y int
}

type Box struct {
	P *Point
}

func mkPoint(v int) *Point {
	p := new(Point)
	p.X = v
	p.Y = v + 1
	return p
}

func boxed(v int) int {
	p := &Point{X: v, Y: v}
	b := Box{P: p}
	return b.P.X + b.P.Y
}

func main() {
	q := mkPoint(3)
	println(q.X, q.Y)
	println(boxed(7))
}
