package main

import "os"

// Phase C 只放行 sync/context/time；os 仍属于范围外。
func main() { _ = os.Args }
