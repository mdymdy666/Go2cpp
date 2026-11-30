package main

import "net"

// Phase D：TCP 客户端（Dial + Write/Read），目标 30014。
func main() {
	conn, _ := net.Dial("tcp", "127.0.0.1:30014")
	conn.Write([]byte("ping-tcp"))
	buf := make([]byte, 64)
	n, _ := conn.Read(buf)
	println(string(buf[0:n]))
	conn.Close()
}
