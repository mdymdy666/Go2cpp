package main

import "fmt"

type Point struct {
	X int
	Y int
}

func (p Point) Sum() int {
	return p.X + p.Y
}

// P4：值接收者方法 -> struct 成员函数。
func main() {
	p := Point{1, 2}
	fmt.Println(p.Sum())
}
