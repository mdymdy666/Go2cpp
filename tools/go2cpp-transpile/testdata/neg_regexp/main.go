package main

import "regexp"

// 未映射的标准库：P3 仍拒绝 import。
func main() {
	_ = regexp.QuoteMeta("a")
}
