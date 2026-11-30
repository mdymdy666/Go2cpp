package main

import "io"

// io.ReadAll 需要 []byte 切片，P2 标 missing。
func main() {
	_ = io.EOF
}
