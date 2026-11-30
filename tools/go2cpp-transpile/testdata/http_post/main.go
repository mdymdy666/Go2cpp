package main

import (
	"io"
	"net/http"
	"strings"
)

// Phase D：HTTP POST 客户端，目标 30010（server 对 Get/Post 都注册同一 handler）。
func main() {
	resp, err := http.Post("http://127.0.0.1:30010/hello", "text/plain", strings.NewReader("post-body"))
	if err != nil {
		println("post failed")
		return
	}
	body, _ := io.ReadAll(resp.Body)
	println(string(body))
}
