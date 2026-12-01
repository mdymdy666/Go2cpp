package main

import "example.com/mm/lib"

// multimodule：workspace 根目录没有 go.mod，两个 module 各产一个 CMake target。
func main() {
	println(lib.Sum(2, 3))
}
