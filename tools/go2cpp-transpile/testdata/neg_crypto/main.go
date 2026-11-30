package main

import "crypto/sha256"

// 未映射的标准库：P3 仍拒绝 import。
func main() {
	_ = sha256.Size
}
