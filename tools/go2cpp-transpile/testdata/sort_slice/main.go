package main

import (
	"fmt"
	"sort"
)

type Item struct {
	X int
}

// P4：struct 切片 + sort.Slice（less 内 items[i]/items[j]）。
func main() {
	items := []Item{{3}, {1}, {2}}
	sort.Slice(items, func(i, j int) bool {
		return items[i].X < items[j].X
	})
	for _, v := range items {
		fmt.Println(v.X)
	}
}
