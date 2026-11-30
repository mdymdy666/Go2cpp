package main

import (
	"io"
	"net/http"
)

// Phase D：HTTP 客户端（http.Get + io.ReadAll），目标 30010。
func main() {
	resp, err := http.Get("http://127.0.0.1:30010/hello")
	if err != nil {
		println("get failed")
		return
	}
	body, _ := io.ReadAll(resp.Body)
	println(string(body))
}
