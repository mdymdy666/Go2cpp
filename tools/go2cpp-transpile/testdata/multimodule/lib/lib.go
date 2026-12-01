package lib

import "example.com/mm/lib/util"

// Sum 演示 workspace 下跨 module 调用链：app -> lib -> lib/util。
func Sum(a, b int) int {
	return a + b + util.One()
}
