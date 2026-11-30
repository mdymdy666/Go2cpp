package main

import "fmt"

// P4：map[string]int 的写/读/comma-ok/delete/len/range。
func main() {
	m := map[string]int{}
	m["a"] = 1
	m["b"] = 2
	v, ok := m["a"]
	fmt.Println(v, ok)
	_, ok2 := m["zz"]
	fmt.Println(ok2)
	delete(m, "a")
	fmt.Println(len(m))
	for k, val := range m {
		fmt.Println(k, val)
	}
}
