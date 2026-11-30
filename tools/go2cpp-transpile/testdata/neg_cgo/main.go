package main

/*
#include <stdlib.h>
*/
import "C"

func main() {
	_ = C.malloc(1)
}
