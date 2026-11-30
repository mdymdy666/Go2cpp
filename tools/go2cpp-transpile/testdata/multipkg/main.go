package main

import "example.com/multipkg/util"

// 多包 MVP：main 调用 util 的包级函数，验证跨包类型检查 / lowering / CMake 依赖。
func main() {
	println(util.Add(2, 3))
	println(util.Neg(7))
}
