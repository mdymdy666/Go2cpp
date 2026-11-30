package main

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// P2：fmt/strings/strconv/errors 的接口级等价（输出 stdout，与 go run 逐字节一致）。
func main() {
	name := "  Go2Cpp  "
	fmt.Println(strings.TrimSpace(name))
	fmt.Println(strings.ToUpper("abc"))
	fmt.Println(strings.Contains("hello", "ell"))
	fmt.Println(strings.HasPrefix("hello", "he"))
	fmt.Println(strings.HasSuffix("hello", "lo"))
	fmt.Println(strings.ReplaceAll("a-b-c", "-", "+"))
	fmt.Printf("%d %s\n", 42, "ok")
	fmt.Println(fmt.Sprintf("sum=%d", 1+2))
	fmt.Println(strconv.Itoa(7))
	err := errors.New("boom")
	fmt.Println(err)
}
