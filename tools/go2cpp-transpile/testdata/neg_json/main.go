package main

import "encoding/json"

// encoding/json 依赖反射，P2 明确标 missing。
func main() {
	_, _ = json.Marshal(1)
}
