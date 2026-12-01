package main

// M4 只读捕获（回归用例）：闭包只读 base，Go 的 -m -m -l 报
// capturing by value: base (addr=false assign=false width=8)，
// 即值快照、没有第二个持有者会观察写入。
// C++ 必须是值捕获 [base]：0 分配、0 引用计数，禁止升级 shared_ptr。
func main() {
	base := 41
	add := func(d int) int {
		return base + d
	}
	println(add(1))
	println(add(2))
}
