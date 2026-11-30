package main

func id[T any](v T) T { return v }

func main() { println(id(1)) }
