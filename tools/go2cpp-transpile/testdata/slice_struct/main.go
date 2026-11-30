package main

import (
	"bytes"
	"sort"
)

type Point struct {
	X int
	Y int
}

// P3：切片 + struct + sort.Ints + bytes.Buffer。
func main() {
	s := []int{3, 1, 2}
	sort.Ints(s)
	for _, v := range s {
		println(v)
	}
	p := Point{1, 2}
	println(p.X + p.Y)
	var b bytes.Buffer
	b.WriteString("hello ")
	b.WriteString("bytes")
	println(b.String())
	b.Reset()
	println(len(b.String()))
}
