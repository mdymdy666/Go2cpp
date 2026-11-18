// HTTP/1.1 端到端压测器（对标 nginx / Go net/http 用）。
//
// 与 wrk 的口径一致：每条连接一个 goroutine，keep-alive 串行请求，
// 支持 pipelining、固定时长、延迟分位、响应体大小校验；不依赖任何外部包。
//
// 用法：
//
//	go build -o /tmp/httpbench/loadgen http_loadgen.go
//	/tmp/httpbench/loadgen -addr 127.0.0.1:8080 -path /hello -conns 16 -duration 5s
//
// 输出一行 JSON，字段：rps / p50_us / p99_us / reqs / bytes / errors / body_bytes。
package main

import (
	"errors"
	"flag"
	"fmt"
	"net"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// respReader 是每连接独立的读缓冲：一次 Read 尽量读满，header 与 body
// 都在同一块缓冲里顺序消费，避免 bufio 的双层拷贝与扩容。
type respReader struct {
	c   net.Conn
	buf []byte
	rp  int
	rl  int
}

func newRespReader(c net.Conn) *respReader {
	return &respReader{c: c, buf: make([]byte, 128*1024)}
}

// fill 把缓冲里未消费的字节搬到头部，再从连接读一块。
func (r *respReader) fill() error {
	if r.rp > 0 {
		copy(r.buf, r.buf[r.rp:r.rl])
		r.rl -= r.rp
		r.rp = 0
	}
	if r.rl == len(r.buf) {
		return errors.New("response header exceeds read buffer")
	}
	n, err := r.c.Read(r.buf[r.rl:])
	if n > 0 {
		r.rl += n
	}
	if err != nil {
		return err
	}
	if n == 0 {
		return errors.New("short read")
	}
	return nil
}

// readResponse 读完一个完整响应（Content-Length 或 chunked），返回状态码与 body 字节数。
func (r *respReader) readResponse(headOnly bool) (int, int64, error) {
	headerEnd := -1
	for {
		if idx := indexCRLFCRLF(r.buf[r.rp:r.rl]); idx >= 0 {
			headerEnd = r.rp + idx
			break
		}
		if r.rl-r.rp > 64*1024 {
			return 0, 0, errors.New("header too large")
		}
		if err := r.fill(); err != nil {
			return 0, 0, err
		}
	}
	head := r.buf[r.rp:headerEnd]
	status := 0
	contentLength := int64(-1)
	chunked := false
	{
		line := head
		if i := bytesIndexByte(line, '\n'); i >= 0 {
			line = line[:i]
		}
		parts := strings.SplitN(string(line), " ", 3)
		if len(parts) < 2 {
			return 0, 0, errors.New("invalid status line")
		}
		status, _ = strconv.Atoi(strings.TrimSpace(parts[1]))
		for _, raw := range strings.Split(string(head), "\r\n")[1:] {
			if raw == "" {
				continue
			}
			colon := strings.IndexByte(raw, ':')
			if colon <= 0 {
				return 0, 0, errors.New("invalid header")
			}
			name := raw[:colon]
			value := strings.TrimSpace(raw[colon+1:])
			switch {
			case strings.EqualFold(name, "Content-Length"):
				contentLength, _ = strconv.ParseInt(value, 10, 64)
			case strings.EqualFold(name, "Transfer-Encoding"):
				chunked = strings.Contains(strings.ToLower(value), "chunked")
			}
		}
	}
	r.rp = headerEnd + 4
	if headOnly || status == 204 || status == 304 || (status >= 100 && status < 200) {
		return status, 0, nil
	}
	if chunked {
		var total int64
		for {
			var line []byte
			for {
				if idx := bytesIndexByte(r.buf[r.rp:r.rl], '\n'); idx >= 0 {
					line = r.buf[r.rp : r.rp+idx]
					r.rp += idx + 1
					break
				}
				if err := r.fill(); err != nil {
					return status, total, err
				}
			}
			sizeStr := string(line)
			if i := strings.IndexByte(sizeStr, ';'); i >= 0 {
				sizeStr = sizeStr[:i]
			}
			size, err := strconv.ParseInt(strings.TrimSpace(sizeStr), 16, 64)
			if err != nil {
				return status, total, errors.New("invalid chunk size")
			}
			if size == 0 {
				for {
					if idx := indexCRLFCRLF(r.buf[r.rp:r.rl]); idx >= 0 {
						r.rp += idx + 4
						break
					}
					if r.rp+2 <= r.rl && r.buf[r.rp] == '\r' && r.buf[r.rp+1] == '\n' {
						r.rp += 2
						break
					}
					if err := r.fill(); err != nil {
						return status, total, err
					}
				}
				return status, total, nil
			}
			remaining := size
			for remaining > 0 {
				avail := int64(r.rl - r.rp)
				if avail == 0 {
					if err := r.fill(); err != nil {
						return status, total, err
					}
					continue
				}
				if avail > remaining {
					avail = remaining
				}
				r.rp += int(avail)
				remaining -= avail
				total += avail
			}
			for {
				if r.rl-r.rp >= 2 {
					r.rp += 2
					break
				}
				if err := r.fill(); err != nil {
					return status, total, err
				}
			}
		}
	}
	if contentLength < 0 {
		return status, 0, errors.New("response without content-length")
	}
	remaining := contentLength
	for remaining > 0 {
		avail := int64(r.rl - r.rp)
		if avail == 0 {
			if err := r.fill(); err != nil {
				return status, 0, err
			}
			continue
		}
		if avail > remaining {
			avail = remaining
		}
		r.rp += int(avail)
		remaining -= avail
	}
	return status, contentLength, nil
}

func indexCRLFCRLF(b []byte) int {
	for i := 0; i+3 < len(b); i++ {
		if b[i] == '\r' && b[i+1] == '\n' && b[i+2] == '\r' && b[i+3] == '\n' {
			return i
		}
	}
	return -1
}

func bytesIndexByte(b []byte, c byte) int {
	for i := range b {
		if b[i] == c {
			return i
		}
	}
	return -1
}

type stats struct {
	mu       sync.Mutex
	latency  []int64
	reqs     int64
	byteSize int64
	errors   int64
}

func main() {
	addr := flag.String("addr", "127.0.0.1:8080", "服务端地址")
	path := flag.String("path", "/hello", "请求路径")
	conns := flag.Int("conns", 16, "并发连接数")
	duration := flag.Duration("duration", 5*time.Second, "压测时长（不含预热）")
	warmup := flag.Duration("warmup", 1*time.Second, "预热时长")
	pipeline := flag.Int("pipeline", 1, "每连接流水线深度（1 = 串行 ping-pong）")
	method := flag.String("method", "GET", "请求方法")
	flag.Parse()
	if *conns <= 0 || *duration <= 0 || *pipeline <= 0 {
		fmt.Fprintln(os.Stderr, "invalid arguments")
		os.Exit(2)
	}

	request := []byte(*method + " " + *path + " HTTP/1.1\r\nHost: " + *addr +
		"\r\nUser-Agent: go2cpp-loadgen\r\nAccept: */*\r\n\r\n")
	requestBatch := make([]byte, 0, len(request)*(*pipeline))
	for i := 0; i < *pipeline; i++ {
		requestBatch = append(requestBatch, request...)
	}

	st := &stats{latency: make([]int64, 0, 1<<20)}
	var stop int32

	connsList := make([]net.Conn, 0, *conns)
	for i := 0; i < *conns; i++ {
		c, err := net.Dial("tcp", *addr)
		if err != nil {
			fmt.Fprintf(os.Stderr, "dial %s: %v\n", *addr, err)
			os.Exit(1)
		}
		if tc, ok := c.(*net.TCPConn); ok {
			_ = tc.SetNoDelay(true)
		}
		connsList = append(connsList, c)
	}

	var wg sync.WaitGroup
	run := func(c net.Conn, measure bool, deadline time.Time) {
		defer wg.Done()
		r := newRespReader(c)
		start := time.Now()
		for time.Now().Before(deadline) {
			if atomic.LoadInt32(&stop) != 0 {
				return
			}
			sendStart := time.Now()
			if _, err := c.Write(requestBatch); err != nil {
				if measure {
					atomic.AddInt64(&st.errors, 1)
				}
				return
			}
			for i := 0; i < *pipeline; i++ {
				status, bodyLen, err := r.readResponse(*method == "HEAD")
				if err != nil {
					if measure {
						atomic.AddInt64(&st.errors, 1)
					}
					return
				}
				if status < 200 || status >= 300 {
					if measure {
						atomic.AddInt64(&st.errors, 1)
					}
				}
				if measure {
					atomic.AddInt64(&st.reqs, 1)
					atomic.AddInt64(&st.byteSize, bodyLen)
				}
			}
			if measure {
				elapsed := time.Since(sendStart).Microseconds()
				if *pipeline > 1 {
					elapsed /= int64(*pipeline)
				}
				st.mu.Lock()
				st.latency = append(st.latency, elapsed)
				st.mu.Unlock()
			}
			if time.Since(start) > 30*time.Second {
				return
			}
		}
	}

	warmDeadline := time.Now().Add(*warmup)
	for _, c := range connsList {
		wg.Add(1)
		go run(c, false, warmDeadline)
	}
	wg.Wait()

	measureStart := time.Now()
	measureDeadline := measureStart.Add(*duration)
	for _, c := range connsList {
		wg.Add(1)
		go run(c, true, measureDeadline)
	}
	wg.Wait()
	measureSeconds := time.Since(measureStart).Seconds()
	atomic.StoreInt32(&stop, 1)
	for _, c := range connsList {
		_ = c.Close()
	}

	st.mu.Lock()
	lat := st.latency
	sort.Slice(lat, func(i, j int) bool { return lat[i] < lat[j] })
	var p50, p99 int64
	if n := len(lat); n > 0 {
		p50 = lat[int(float64(n)*0.50)]
		p99 = lat[int(float64(n)*0.99)]
	}
	st.mu.Unlock()
	reqs := atomic.LoadInt64(&st.reqs)
	bytes := atomic.LoadInt64(&st.byteSize)
	errs := atomic.LoadInt64(&st.errors)
	perResp := int64(0)
	if reqs > 0 {
		perResp = bytes / reqs
	}
	fmt.Printf(`{"addr":%q,"path":%q,"conns":%d,"pipeline":%d,"seconds":%.3f,"reqs":%d,"rps":%.1f,"p50_us":%d,"p99_us":%d,"body_bytes":%d,"errors":%d}`+"\n",
		*addr, *path, *conns, *pipeline, measureSeconds, reqs,
		float64(reqs)/measureSeconds, p50, p99, perResp, errs)
}
