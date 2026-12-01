package main

import "example.com/iok/internal/mathx"

// internal_ok：同 module 内引用 internal 包，转译必须成功。
func main() {
	println(mathx.Double(21))
}
