package main

// 场景 4：结构体指针字段 —— Holder 与 Node 各一次堆分配。
// 期望 2 次 new（make_shared<Holder> + make_shared<Node>）。

type Node struct {
	Val int
}

type Holder struct {
	P *Node
}

func main() {
	h := &Holder{P: &Node{Val: 1}}
	println(h.P.Val)
}
