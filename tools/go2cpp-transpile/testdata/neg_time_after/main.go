package main

import "time"

func main() {
	ch := make(chan int, 1)
	select {
	case ch <- 1:
	case <-time.After(time.Second):
	}
}
