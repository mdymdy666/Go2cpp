// path 模块 5 维对照（Go 侧）：与 bench_path.cpp 使用同一组输入。
//
// 运行：cd /UserData/CodexWorkSpace/Go2cpp && GO111MODULE=off go run bench/path/bench_path_go.go
package main

import (
	"fmt"
	"path/filepath"
	"time"
)

var sink int

func bench(name string, n int, fn func(int) int) {
	start := time.Now()
	for i := 0; i < n; i++ {
		sink += fn(i)
	}
	ns := float64(time.Since(start).Nanoseconds()) / float64(n)
	fmt.Printf("RESULT impl=go op=%s ns=%.3f mops=%.2f sink=%d\n", name, ns, 1000.0/ns, sink)
}

func main() {
	parts := [4][4]string{
		{"usr", "local", "share", "app.ini"},
		{"etc", "go2cpp", "", "config.toml"},
		{"", "var", "log", "app.log"},
		{"opt", "app", "bin", "run"},
	}
	cleanPaths := []string{
		"/usr/local/share/app.ini",
		"./config/../conf/app.ini",
		"a/b/c/../../d//./e",
		"../a/./b/../../c",
		"目录/文件.txt/../日志.log",
	}
	pairs := [4][2]string{
		{"*.cpp", "file.cpp"},
		{"src/*.h", "src/a.h"},
		{"a?c", "abc"},
		{"[a-z]*", "hello"},
	}
	const n = 1000000
	bench("Join", n, func(i int) int {
		p := parts[i&3]
		return len(filepath.Join(p[0], p[1], p[2], p[3]))
	})
	bench("Clean", n, func(i int) int { return len(filepath.Clean(cleanPaths[i%5])) })
	bench("Match", n, func(i int) int {
		p := pairs[i&3]
		ok, _ := filepath.Match(p[0], p[1])
		if ok {
			return 1
		}
		return 0
	})
	bench("Base", n, func(i int) int { return len(filepath.Base(cleanPaths[i%5])) })
	bench("Rel", n, func(int) int {
		out, err := filepath.Rel("/usr/local/share/app.ini", "/usr/local/conf/app.ini")
		if err != nil {
			return 0
		}
		return len(out)
	})
	bench("ToSlash", n, func(int) int { return len(filepath.ToSlash("src/path/module/file.cpp")) })
	bench("IsAbs", n, func(i int) int {
		if filepath.IsAbs(cleanPaths[i%5]) {
			return 1
		}
		return 0
	})
}
