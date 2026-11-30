package main

import (
	"bytes"
	"fmt"
	"io"
	"strings"
)

// P4 收尾：strings.NewReader + io.ReadAll + io.Copy(&buf, r) + buf.String()。
func main() {
	r := strings.NewReader("hello io")
	data, _ := io.ReadAll(r)
	fmt.Println(len(data))
	fmt.Println(string(data))
	var buf bytes.Buffer
	r2 := strings.NewReader("copied")
	io.Copy(&buf, r2)
	fmt.Println(buf.String())
}
