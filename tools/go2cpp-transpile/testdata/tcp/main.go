package main

import "net"

// Phase D：TCP echo server 模式（单连接：读一次、写回、关闭），端口 30012。
func main() {
	ln, _ := net.Listen("tcp", ":30012")
	for {
		conn, _ := ln.Accept()
		go func() {
			buf := make([]byte, 128)
			n, _ := conn.Read(buf)
			conn.Write(buf[0:n])
			conn.Close()
		}()
	}
}
