package main

// P3：切片字面量 / append / len / index / slice / range。
func main() {
	s := []int{3, 1, 2}
	s = append(s, 4)
	println(len(s))
	println(s[1])
	t := s[1:3]
	println(len(t))
	for _, v := range s {
		println(v)
	}
}
