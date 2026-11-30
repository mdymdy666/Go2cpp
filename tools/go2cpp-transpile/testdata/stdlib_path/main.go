package main

import (
	"fmt"
	"path/filepath"
)

func main() {
	fmt.Println(filepath.Join("a", "b"))
	fmt.Println(filepath.Base("a/b.txt"))
	fmt.Println(filepath.Dir("a/b.txt"))
}
