package main

// M9 循环引用：Node.Next 自环。-gc-model 在生成期拒绝（shared_ptr 计数无法回收环），
// go run 可正常执行；本用例只做负向断言，不参与产物 diff。
type Node struct {
	Next *Node
	V    int
}

func main() {
	a := &Node{V: 1}
	b := &Node{V: 2}
	a.Next = b
	b.Next = a
	println(a.V)
}
