package main

import "example.com/in/lib/internal/secret"

// internal_violation：跨 module 引用 internal，转译器必须拒绝（不能静默通过）。
func main() {
	println(secret.Token())
}
