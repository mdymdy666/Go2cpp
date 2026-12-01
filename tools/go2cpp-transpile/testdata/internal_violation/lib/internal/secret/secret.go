package secret

// Token 位于 lib 的 internal 下，app module 不允许引用。
func Token() string { return "s3cr3t" }
