package main

import (
	"errors"
	"fmt"
)

// P5：interface{} + 类型断言 + errors.Is（error 退化为消息串）。
func main() {
	errBoom := errors.New("boom")
	var x interface{} = 42
	fmt.Println(x)
	if v, ok := x.(int); ok {
		fmt.Println(v + 1)
	}
	err := errBoom
	fmt.Println(errors.Is(err, errBoom))
}
