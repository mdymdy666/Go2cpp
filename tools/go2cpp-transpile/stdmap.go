package main

// 标准库子集映射（Phase C）：Go 的 sync/context/time API -> Go2Cpp 运行时符号。
//
// 原则：只登记「已在 include/go2cpp/go/*.go.hpp 中确认过签名」的条目；
// 未登记的一律 unsupported（带 file:line），不猜签名、不生成近似代码。

import (
	"go/types"
)

// allowedStdlib 是 Phase C 允许 import 的标准库包（其余仍拒绝，等 Phase D 映射表）。
var allowedStdlib = map[string]bool{
	"sync":          true,
	"context":       true,
	"time":          true,
	"net/http":      true,
	"net":           true,
	"fmt":           true,
	"io":            true,
	"strings":       true,
	"strconv":       true,
	"errors":        true,
	"math":          true,
	"net/url":       true,
	"path/filepath": true,
	"os":            true,
	"sort":          true,
	"bytes":         true,
}

// stdTypeMap：Go 命名类型 -> C++ 类型（键为 "pkg.Name"）。
var stdTypeMap = map[string]string{
	"sync.WaitGroup":  "go::WaitGroup",
	"sync.Mutex":      "go::Mutex",
	"sync.RWMutex":    "go::RWMutex",
	"sync.Once":       "go::Once",
	"sync.Cond":       "go::Cond",
	"context.Context": "go::ContextPtr",
	"time.Duration":   "go::Duration",
	"time.Time":       "go::Time",
	"bytes.Buffer":    "std::string",
}

// stdFuncMap：Go 包级函数 -> C++ 可调用符号。
var stdFuncMap = map[string]string{
	"context.Background":  "go::Background",
	"context.TODO":        "go::TODO",
	"context.WithCancel":  "go::WithCancel",
	"context.WithTimeout": "go::WithTimeout",
	"time.Sleep":          "go::Sleep",
	"time.Now":            "go::Now",
	"time.Since":          "go::Since",
	"time.After":          "go::AfterChan",
}

// stdConstMap：Go 包级常量 -> C++ 常量。
var stdConstMap = map[string]string{
	"time.Nanosecond":  "go::Nanosecond",
	"time.Microsecond": "go::Microsecond",
	"time.Millisecond": "go::Millisecond",
	"time.Second":      "go::Second",
	"time.Minute":      "go::Minute",
	"time.Hour":        "go::Hour",
}

// stdMethodMap：Go 方法 -> C++ 方法名。同名也登记，用于校验 receiver 类型与 API 覆盖。
var stdMethodMap = map[string]string{
	"sync.WaitGroup.Add":       "Add",
	"sync.WaitGroup.Done":      "Done",
	"sync.WaitGroup.Wait":      "Wait",
	"sync.Mutex.Lock":          "Lock",
	"sync.Mutex.Unlock":        "Unlock",
	"sync.Mutex.TryLock":       "TryLock",
	"sync.RWMutex.RLock":       "RLock",
	"sync.RWMutex.RUnlock":     "RUnlock",
	"sync.RWMutex.Lock":        "Lock",
	"sync.RWMutex.Unlock":      "Unlock",
	"sync.Once.Do":             "Do",
	"context.Context.Done":     "Done",
	"context.Context.Err":      "Err",
	"bytes.Buffer.WriteString": "WriteString",
	"bytes.Buffer.String":      "String",
	"bytes.Buffer.Reset":       "Reset",
}

// stdKey 拼接映射表的键。
func stdKey(pkgPath, name string) string { return pkgPath + "." + name }

// stdTypeName 查命名类型映射。
func stdTypeName(pkgPath, name string) (string, bool) {
	cpp, ok := stdTypeMap[stdKey(pkgPath, name)]
	return cpp, ok
}

// stdMethodKey 由 receiver 类型与方法名得到映射键（去掉指针）。
func stdMethodKey(t types.Type, sel string) (string, bool) {
	t = types.Unalias(t)
	if p, ok := t.(*types.Pointer); ok {
		t = types.Unalias(p.Elem())
	}
	named, ok := t.(*types.Named)
	if !ok {
		return "", false
	}
	obj := named.Obj()
	if obj.Pkg() == nil {
		return "", false
	}
	key := stdKey(obj.Pkg().Path(), obj.Name()) + "." + sel
	if _, ok := stdMethodMap[key]; !ok {
		return "", false
	}
	return key, true
}
