// bufio 工业对照（Go 侧）：bufio.Reader.ReadString('\n') 读 1e6 行。
// 运行：go run bench/bufio/bench_bufio_industry.go
package main

import (
	"bufio"
	"bytes"
	"fmt"
	"io"
	"runtime"
	"syscall"
	"time"
)

type countingReader struct {
	inner io.Reader
	calls int
}

func (c *countingReader) Read(p []byte) (int, error) {
	c.calls++
	return c.inner.Read(p)
}

func buildLines(n int) []byte {
	var buffer bytes.Buffer
	buffer.Grow(n * 16)
	for i := 0; i < n; i++ {
		fmt.Fprintf(&buffer, "%07d payload\n", i)
	}
	return buffer.Bytes()
}

func peakRssKib() uint64 {
	var usage syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &usage); err != nil {
		return 0
	}
	return uint64(usage.Maxrss)
}

func main() {
	const lines = 1000000
	text := buildLines(lines)
	source := &countingReader{inner: bytes.NewReader(text)}
	reader := bufio.NewReaderSize(source, 64*1024)

	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)

	start := time.Now()
	count := 0
	for {
		if _, err := reader.ReadString('\n'); err != nil {
			break
		}
		count++
	}
	elapsed := time.Since(start)
	runtime.ReadMemStats(&after)

	seconds := elapsed.Seconds()
	mib := float64(len(text)) / (1024.0 * 1024.0)
	fmt.Printf("impl=go lines=%d bytes=%d seconds=%.6f mibps=%.1f ns_per_line=%.2f src_calls=%d maxrss_kib=%d mallocs=%d\n",
		count, len(text), seconds, mib/seconds,
		seconds*1e9/float64(count), source.calls, peakRssKib(),
		after.Mallocs-before.Mallocs)
}
