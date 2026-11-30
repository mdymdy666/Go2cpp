package main

// P0 22 行样例的裁剪版：只保留 goroutine + channel + 基础类型，
// 去掉 select / defer / error / fmt，作为 P1 的 golden 输入。
func main() {
	jobs, done := make(chan int, 2), make(chan int, 1)
	go func() {
		sum := 0
		for j := range jobs {
			sum = sum + j
		}
		done <- sum
		close(done)
	}()
	jobs <- 3
	jobs <- 4
	jobs <- -1
	close(jobs)
	total := <-done
	println(total)
}
