package main

import (
	"fmt"
	"net/http"
)

// Phase D：最小 HTTP server 模式（HandleFunc + ListenAndServe）。
// 转译目标：bento::HttpServer，端口 30010（避开 30000/30001）。
func main() {
	http.HandleFunc("/hello", func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, "hello from go2cpp")
	})
	http.HandleFunc("/ping", func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, "pong")
	})
	http.ListenAndServe(":30010", nil)
}
