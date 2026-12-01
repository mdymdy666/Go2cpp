package main

// 负向用例：struct 指针字段自引用构成环。Go 的 GC 能回收，
// shared_ptr 的引用计数不能；-gc-model 必须在生成期显式拒绝。

type Node struct {
	Next *Node
	Val  int
}

func main() {
	n := &Node{Val: 1}
	println(n.Val)
}
