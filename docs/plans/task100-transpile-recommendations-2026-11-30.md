# Go → C++ 转译建议（大任务 100 · P0）

> 基于：`go1.27.1`、Go2Cpp @ `401b357`、g++ 13.3.0。目标不是文本替换，而是 **AST 级、类型感知** 的转译；
> 三份调研的结论汇总：项目结构见 `go-project-structure-2026-11-30.md`，语法映射见 `go-syntax-2026-11-30.md`。

## 1. 分层建议：直接映射 / 受限 / 不支持

| 层 | 特性 | 策略 | 验收方式 |
|---|---|---|---|
| **直接映射（S）** | 基础类型、const/iota、struct/方法、闭包、defer、map/slice 基本操作、`if err != nil` | 语法直译 + Go2Cpp 别名层（`go::Chan`/`go::error`） | 生成代码零人工修改即编译 |
| **受限映射（M）** | 嵌入、接口、类型断言、泛型、goroutine、channel、select、error 链、init、string/rune、nil、slice 别名 | **必须用 `go/types` 信息**；必要时加注解/生成辅助类型；把隐式接口改成显式虚基类 | golden test：Go 样例 → 生成 C++ → 编译+运行输出一致 |
| **不支持（L）** | `reflect`、`cgo`、`unsafe`、`runtime.SetFinalizer`、`go:linkname`、`plugin` | **显式报错并给 file:line**，不静默生成错误代码；`encoding/json` 类反射库用代码生成替代 | 负向测试：必须报 `unsupported`，不得产出半成品 |

**判定原则**：能用 `go/types` 证明的（类型、方法集、接口满足、泛型实例）→ 生成；只能运行期知道的（反射、cgo）→ 拒绝；
介于两者之间的（接口动态分派、类型断言）→ 生成带类型标签的 `std::any`/`variant` + 受控 `dynamic_cast`。

## 2. 工具链建议：`go/ast` + `go/types` 做前端

- **本机可用**：`/usr/local/go/src/go/ast/ast.go`、`go/parser/parser.go:84 ParseFile`、`go/types/api.go:122 Config`、`api.go:202 Info`、`go/importer/importer.go:48 ForCompiler` 均在 GOROOT；
  `go list -json -deps ./...` 可得到包图/文件集/import path（本机已验证：`cmd/go` 334 个依赖、`encoding/json` 74 个）。
- **不可用**：`golang.org/x/tools/go/packages` 不在 GOROOT，模块缓存也没有；tree-sitter / tree-sitter-go 未安装（`which tree-sitter` 空），且本机 WSL 无外网。
- **推荐流水线**：
  1. `go list -json -deps` → 包图 + 构建标签筛选后的文件列表；
  2. `go/parser.ParseFile(..., parser.ParseComments)` → AST；
  3. `go/types.Config{Importer: importer.ForCompiler(...)}.Check(...)` → `types.Info`（Types/Defs/Uses/Selections/Scopes）；
  4. **Typed IR**（包/声明/语句/表达式 + 类型 + 位置）→  lowering；
  5. 发射 C++20：每包一个 `.hpp/.cpp` + `CMakeLists.txt`；统一 `#include "go2cpp/..."`；
  6. `clang-format` 格式化；`g++ -std=c++20 -Iinclude -fsyntax-only` 作为每步门禁。
- **tree-sitter-go 的定位**：只适合编辑器/容错解析/增量场景；没有类型信息，无法判定接口方法集与泛型实例，**不能作为语义转译前端**。若后续要做 IDE 插件，可作为第二解析器。
- **为什么不用 clang AST 反推**：Go 前端语义（方法集、嵌入提升、nil、defer 参数求值）在 C++ AST 中已丢失，必须先保留 Go 类型信息。

## 3. MVP 定义（P1 最小可行集）

**范围**：单文件、单 package、无第三方依赖、无泛型、无反射/cgo/unsafe、无 init/多包；**必须有** goroutine、channel、select（含 default）、defer、error（Wrap/Is）。
**通过标准**：① `go vet` 通过；② 生成的 C++ 在 `g++ -std=c++20 -Iinclude` 下 0 error；③ 运行输出与 Go 一致；④ 不手改生成代码。

**Go 输入（22 行，实编译于 /tmp/go-research/examples/mvp_doc/main.go）**：

```go
package main

import ("errors"; "fmt")

var ErrNeg = errors.New("negative")

func parse(j int) (string, error) {
	if j < 0 { return "", fmt.Errorf("bad %d: %w", j, ErrNeg) }
	return fmt.Sprintf("sq=%d", j*j), nil
}

func main() {
	jobs, errs := make(chan int, 2), make(chan error, 2)
	go func() {
		defer close(errs)
		for j := range jobs {
			if _, err := parse(j); err != nil { select { case errs <- err: default: } }
		}
	}()
	jobs <- 3; jobs <- -1; close(jobs)
	for err := range errs { fmt.Println(errors.Is(err, ErrNeg), err) }
}
```

**手写 C++ 目标（实编译于 /tmp/go-research/examples/mvp.cpp）**：

```cpp
#include "go2cpp/control_flow.hpp"
#include "go2cpp/go/chan.go.hpp"
#include "go2cpp/go/error.go.hpp"
#include "go2cpp/scheduler.hpp"
#include <chrono>
#include <iostream>
#include <string>
using namespace std::chrono_literals;

int main() {
  const go2cpp::go::error ErrNeg = go2cpp::go::New("negative");
  auto parse = [ErrNeg](int j) -> std::pair<std::string, go2cpp::go::error> {
    if (j < 0) return {"", go2cpp::go::Wrap(ErrNeg, "bad " + std::to_string(j))};
    return {"sq=" + std::to_string(j * j), nullptr};
  };
  auto jobs = go2cpp::go::MakeChan<int>(2);
  auto errs = go2cpp::go::MakeChan<go2cpp::go::error>(2);
  go2cpp::Scheduler sched(1); sched.start();
  sched.spawn([jobs, errs, parse]() mutable {
    go2cpp::defer done([errs]() mutable { errs.Close(); });
    for (;;) {
      auto [j, ok] = jobs.Recv(); if (!ok) return;
      auto [s, err] = parse(j); (void)s;
      if (err) (void)go2cpp::go::Select({errs.SendCase(err), go2cpp::go::DefaultCase()});
    }
  });
  jobs.Send(3); jobs.Send(-1); jobs.Close();
  for (;;) { auto [err, ok] = errs.Recv(); if (!ok) break;
    std::cout << std::boolalpha << go2cpp::go::Is(err, ErrNeg) << " "
              << go2cpp::go::ErrorString(err) << "\n"; }
  sched.shutdown_for(2s);
}
```

**转译器要生成的 6 个关键决策（从这个样例抽象）**：
1. `go func(){...}()` → `Scheduler::spawn([...]() mutable {...})`；`main` 里插 `Scheduler` 启动/关闭；
2. `make(chan T, n)` → `go::MakeChan<T>(n)`；`for range ch` → `Recv()` 循环；
3. `select { case ch <- v: default: }` → `Select({ch.SendCase(v), DefaultCase()})`；
4. `defer close(errs)` → `go2cpp::defer`（lambda 要 `mutable` 才能调用非 const 的 `Close`）；
5. `fmt.Errorf("%w")` → `go::Wrap`；`errors.Is` → `go::Is`；`if err != nil` → `if (err)`；
6. `fmt.Sprintf/Println` → `go2cpp::Sprintf`/`std::cout`（或后续 `fmt` 别名层）。

## 4. 工作量估计（人日，1 人熟悉 Go+C++）

| 阶段 | 内容 | 估计 | 规模 |
|---|---|---|---|
| **P1 MVP** | 单文件/单包、AST→IR→C++、MVP 样例、20 个 golden tests、CMake 模板 | **4–6 人日** | S |
| **P2 多包** | `go list` 包图、import 解析、init 拓扑、internal 检查、循环依赖报错 | **6–10 人日** | M |
| **P3 并发** | goroutine/chan/select/context 语义、defer/panic 边界、压力/泄漏测试 | **8–12 人日** | M/L |
| **P4 工具链** | CLI（`go2cpp-transpile <dir> -o <out>`）、错误定位、增量缓存、golden 回归 | **6–8 人日** | M |
| **P5 标准库/生态** | fmt/strings/os/net/http/encoding/json 子集 + 三方包映射表 | **15–25 人日** | L |
| **合计** | 不含 reflect/cgo/unsafe | **39–61 人日** | — |

> 假设：复用 Go2Cpp 现有 Fiber/Channel/Error/JSON 运行时；不做通用反射；标准库只做项目实际用到的子集。
> 若要求 `encoding/json` 全语义，P5 至少再加 10–15 人日（反射/代码生成）。

## 5. 风险与下一步

1. **API 漂移**：README:236 的 `go2cpp::fiber::go` 不存在，实际用 `Scheduler::spawn`（`concurrency/scheduler/scheduler.hpp:1155`）；P1 开始前先冻结「转译目标 API 清单」并加编译门禁。
2. **所有权/GC**：P1 限定「无指针逃逸/无环」，P2 再引入 `shared_ptr` 策略；不要一开始就做通用 GC。
3. **接口/反射**：接口用显式虚基类 + `go/types` 方法集；反射在 P5 前保持“报错”，避免生成不可维护代码。
4. **假验证**：每个阶段必须「golden Go 输入 → 生成 C++ → 编译 → 运行输出 diff」，不能只看 `-fsyntax-only`。
5. **下一步（P1 第一刀）**：实现 `go list -json` + `go/parser` + `go/types` 的骨架，先跑通上面 22 行 MVP 的 6 条决策，再扩到多文件单包。
