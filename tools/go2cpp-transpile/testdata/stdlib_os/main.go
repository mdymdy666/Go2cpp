package main

import (
	"fmt"
	"os"
)

func main() {
	fmt.Println(os.Getenv("G2C_TEST_ENV"))
}
