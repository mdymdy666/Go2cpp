package main

// 只有声明没有 Go 实现：实现由同目录 main.s 提供（转译器应在 go list 阶段拒绝）。
func asmAdd(a, b int) int

func main() { println(asmAdd(1, 2)) }
