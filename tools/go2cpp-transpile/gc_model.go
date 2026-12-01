package main

// gc_model.go 是「GC 分类内存模型」PoC 的独立 lowering，**不接 lower.go 主流程**：
// 只有显式传 -gc-model 时才走这里，既有生成路径完全不受影响。
//
// 分类策略（A2 分类表 M1–M9，见 docs/plans/gc-memory-model-2026-12-01.md）：
//   - M1/M2 不逃逸局部值/复合值 -> 栈上值语义，0 分配、0 RC（auto x = 42 / Point{...}）；
//   - M3   逃逸但单所有者       -> std::unique_ptr；赋给 struct 指针字段且之后不再
//                                  使用该变量时 std::move 进字段（所有权移入父对象）；
//   - M4   共享（闭包写捕获 / 指针跨函数边界） -> std::shared_ptr（仅此处用 RC）；
//                                  闭包**只读**捕获按值拷贝，不升级 shared_ptr（A2 §3.5）；
//   - M5   循环内批量            -> std::pmr::monotonic_buffer_resource 线性分配，
//                                  函数 scope 结束整体释放；只允许 trivial struct（不调析构）；
//   - M9   循环引用              -> gcCheckCycles 生成期拒绝，不落盘半成品；
//                                  //go2cpp:weak 标注解析**未实现**（PoC 范围外，见报告）。
//
// 判定口径（PoC 的保守子集，未覆盖的一律 unsupported，不静默生成）：
//   - 指针作为实参传给同包函数、或作为返回值返回 -> M4 共享（跨函数边界保守处理）；
//   - 函数返回局部新建指针时，若调用点接收变量不共享 -> M3 unique_ptr（跨函数数据流
//     做一次不动点传播）；返回**参数**指针 -> 参数按 M4 shared_ptr（所有权不转移）；
//   - struct 的 *T 字段 -> std::unique_ptr<T>（内联字段），只接受 move 进入，不接受
//     shared_ptr 赋值（PoC 未实现混合字段）；
//   - 闭包写捕获的标量 -> std::make_shared<标量>，lambda 内用 (*x) 读写（模拟 Go 的
//     堆变量）；只读捕获的标量 -> lambda 值捕获（0 分配、0 RC）。
//
// PoC 支持子集（其余一律 unsupported）：
//   - 单包；struct 类型（字段为基础类型或 *本包struct）；无嵌入字段；
//   - 函数无 receiver / 无泛型 / 无命名返回值；参数与返回值 0 或 1 个；
//   - 语句：:=（单值）、赋值/复合赋值、表达式语句、return、if/else、var、for（Init/Cond/Post 齐全）；
//   - 表达式：标识符、基本字面量、&T{...}、new(T)、T{...}、字段访问、同包函数调用、
//     函数字面量（一层闭包）、println/print。

import (
	"fmt"
	"go/ast"
	"go/token"
	"go/types"
	"os"
	"path/filepath"
	"sort"
	"strings"
)

// GCModelClassified 是分类内存模型的模型名（默认）。
const GCModelClassified = "classified"

// GCModelSharedPtr 是旧模型名（兼容 -gc-model=shared_ptr 调用）；分类模型下
// gc_ptrs 的指针全部落在 M4，产物与旧 shared_ptr 模型一致。
const GCModelSharedPtr = "shared_ptr"

// GCModelOptions 控制 -gc-model 的生成行为。
type GCModelOptions struct {
	Model string
}

type gcStruct struct {
	Name   string
	At     Pos
	Fields []gcField
}

type gcField struct {
	Name string
	At   Pos
	Type types.Type
}

type gcParam struct {
	Name string
	At   Pos
	Type types.Type
	Var  *types.Var
}

type gcFunc struct {
	Name   string
	At     Pos
	IsMain bool
	Params []gcParam
	Result types.Type
	Body   *ast.BlockStmt
}

// gcVarMode 是变量级策略（A2 §3.3「变量级策略」的落地）。
type gcVarMode int

const (
	gcModeValue  gcVarMode = iota // M1/M2 栈上值
	gcModeUnique                  // M3 单所有者 unique_ptr
	gcModeShared                  // M4 共享 shared_ptr
	gcModeBoxed                   // M4 写捕获的标量：shared_ptr<标量>
	gcModeArena                   // M5 pmr arena
)

func (m gcVarMode) note() string {
	switch m {
	case gcModeValue:
		return "M1/M2 不逃逸局部值：栈上值语义，0 分配、0 RC"
	case gcModeUnique:
		return "M3 逃逸单所有者：unique_ptr，无 RC；析构点确定"
	case gcModeShared:
		return "M4 共享：shared_ptr（仅共享类使用 RC）"
	case gcModeBoxed:
		return "M4 写捕获：shared_ptr 装箱（模拟 Go 的堆变量）"
	case gcModeArena:
		return "M5 循环内批量：pmr arena 线性分配，scope 结束整体释放"
	}
	return ""
}

// gcAnalysis 是分类分析的产物，供签名与语句生成共同使用。
type gcAnalysis struct {
	sharedVars map[*types.Var]bool // 需要 M4 shared_ptr 的指针/标量
	boxedVars  map[*types.Var]bool // 写捕获的标量：shared_ptr<值>
	arenaVars  map[*types.Var]bool // M5 arena 分配
	movedVars  map[*types.Var]bool // M3 move 进 struct 字段

	writeCaps map[*ast.FuncLit]map[*types.Var]bool
	readCaps  map[*ast.FuncLit]map[*types.Var]bool

	sharedFunc map[string]bool          // 返回 *T 用 shared_ptr 的函数
	retParams  map[string]bool          // 有 return 参数的函数
	returnVars map[string][]*types.Var  // 各函数返回的局部变量
	callOf     map[*types.Var]string    // q := f(...) 的 f
	varFunc    map[*types.Var]string    // 变量所属函数
	arenaFunc  map[string]bool          // 使用 arena 的函数
	returned   map[*types.Var]bool      // 被 return 的变量
	moveAt     map[*types.Var]token.Pos // move 候选位置（复合字面量字段值）
	lastUse    map[*types.Var]token.Pos // 最后一次使用位置
	forCand    map[*types.Var]bool      // for 循环体内的指针变量候选
}

func newGCAnalysis() *gcAnalysis {
	return &gcAnalysis{
		sharedVars: map[*types.Var]bool{},
		boxedVars:  map[*types.Var]bool{},
		arenaVars:  map[*types.Var]bool{},
		movedVars:  map[*types.Var]bool{},
		writeCaps:  map[*ast.FuncLit]map[*types.Var]bool{},
		readCaps:   map[*ast.FuncLit]map[*types.Var]bool{},
		sharedFunc: map[string]bool{},
		retParams:  map[string]bool{},
		returnVars: map[string][]*types.Var{},
		callOf:     map[*types.Var]string{},
		varFunc:    map[*types.Var]string{},
		arenaFunc:  map[string]bool{},
		returned:   map[*types.Var]bool{},
		moveAt:     map[*types.Var]token.Pos{},
		lastUse:    map[*types.Var]token.Pos{},
		forCand:    map[*types.Var]bool{},
	}
}

// EmitGCModel 把单包里的最小指针场景按分类模型生成到 outDir/gc_model.cpp。
// 先完成全部校验与内容拼接，成功后才创建目录落盘（与 EmitProject 一致）。
func EmitGCModel(set *ProjectSet, outDir string, opts GCModelOptions) error {
	if opts.Model != GCModelClassified && opts.Model != GCModelSharedPtr {
		return fmt.Errorf("未知 -gc-model 值 %q（支持 %s）", opts.Model, GCModelClassified)
	}
	if len(set.Order) != 1 {
		return fmt.Errorf("-gc-model 只支持单包（当前 %d 个包）", len(set.Order))
	}
	def := set.Pkgs[set.Order[0]]

	structs, byName, err := gcCollectStructs(def)
	if err != nil {
		return err
	}
	if err := gcCheckCycles(structs); err != nil {
		return err
	}
	funcs, byFunc, err := gcCollectFuncs(def)
	if err != nil {
		return err
	}
	ana, err := gcAnalyze(def, funcs)
	if err != nil {
		return err
	}

	src, err := gcBuildSource(def, structs, byName, funcs, byFunc, ana)
	if err != nil {
		return err
	}

	if err := os.MkdirAll(outDir, 0o755); err != nil {
		return fmt.Errorf("创建输出目录 %s 失败: %w", outDir, err)
	}
	path := filepath.Join(outDir, "gc_model.cpp")
	if err := os.WriteFile(path, []byte(src), 0o644); err != nil {
		return fmt.Errorf("写入 %s 失败: %w", path, err)
	}
	return nil
}

func (l *gcLower) pos(n ast.Node) Pos {
	return posOf(l.def.Fset, l.def.SrcDir, n.Pos())
}

// gcCollectStructs 收集包内 struct 定义；字段类型先不校验（生成时统一报错），
// 但嵌入字段与别名/命名非 struct 类型立即拒绝。
func gcCollectStructs(def *Project) ([]*gcStruct, map[string]*gcStruct, error) {
	var out []*gcStruct
	byName := make(map[string]*gcStruct)
	at := func(n ast.Node) Pos { return posOf(def.Fset, def.SrcDir, n.Pos()) }
	for _, f := range def.Files {
		for _, decl := range f.Decls {
			gd, ok := decl.(*ast.GenDecl)
			if !ok || gd.Tok != token.TYPE {
				continue
			}
			for _, spec := range gd.Specs {
				ts, ok := spec.(*ast.TypeSpec)
				if !ok {
					return nil, nil, unsupported(at(spec), "非 TypeSpec 的类型声明")
				}
				st, ok := ts.Type.(*ast.StructType)
				if !ok {
					return nil, nil, unsupported(at(ts), "type %s（GC PoC 只支持 struct 类型）", ts.Name.Name)
				}
				if _, dup := byName[ts.Name.Name]; dup {
					return nil, nil, unsupported(at(ts), "重复的 struct 类型 %s", ts.Name.Name)
				}
				gs := &gcStruct{Name: ts.Name.Name, At: at(ts)}
				for _, fl := range st.Fields.List {
					if len(fl.Names) == 0 {
						return nil, nil, unsupported(at(fl), "嵌入字段（GC PoC 不支持）")
					}
					ft := def.Info.TypeOf(fl.Type)
					if ft == nil {
						return nil, nil, unsupported(at(fl), "无法确定字段 %s 的类型", fl.Names[0].Name)
					}
					for _, n := range fl.Names {
						gs.Fields = append(gs.Fields, gcField{Name: n.Name, At: at(n), Type: ft})
					}
				}
				out = append(out, gs)
				byName[gs.Name] = gs
			}
		}
	}
	return out, byName, nil
}

// gcCheckCycles 对「struct 指针字段」建图并找环（M9 的生成期拒绝）。
// shared_ptr 的引用计数无法回收环（Go 的 GC 可以），PoC 选择显式拒绝，
// 而不是生成会泄漏的代码。
//
// 未完成（PoC 范围外，明确记录）：`//go2cpp:weak` 标注解析。按 A2 §4.1 的设计，
// 命中环后应要求环上至少一条边被标注为 weak 才放行；当前没有解析标注，
// 所有环一律拒绝。泄漏兜底见 docs/plans/gc-classified-poc-2026-12-01.md。
func gcCheckCycles(structs []*gcStruct) error {
	const (
		unvisited = 0
		visiting  = 1
		done      = 2
	)
	byName := make(map[string]*gcStruct, len(structs))
	for _, s := range structs {
		byName[s.Name] = s
	}
	state := make(map[string]int, len(structs))
	var stack []string

	var visit func(*gcStruct) error
	visit = func(s *gcStruct) error {
		state[s.Name] = visiting
		stack = append(stack, s.Name)
		for _, f := range s.Fields {
			ptr, ok := types.Unalias(f.Type).(*types.Pointer)
			if !ok {
				continue
			}
			named, ok := types.Unalias(ptr.Elem()).(*types.Named)
			if !ok {
				continue
			}
			next := byName[named.Obj().Name()]
			if next == nil {
				continue
			}
			switch state[next.Name] {
			case visiting:
				cycle := append(append([]string{}, stack...), next.Name)
				return unsupported(f.At, "循环引用 M9 %s（shared_ptr 引用计数无法回收环；//go2cpp:weak 标注解析未实现，PoC 一律拒绝，见 docs/plans/gc-classified-poc-2026-12-01.md）", strings.Join(cycle, " -> "))
			case unvisited:
				if err := visit(next); err != nil {
					return err
				}
			}
		}
		state[s.Name] = done
		stack = stack[:len(stack)-1]
		return nil
	}
	for _, s := range structs {
		if state[s.Name] == unvisited {
			if err := visit(s); err != nil {
				return err
			}
		}
	}
	return nil
}

// gcCollectFuncs 收集无 receiver 的函数；参数/返回类型在生成阶段统一映射。
func gcCollectFuncs(def *Project) ([]*gcFunc, map[string]*gcFunc, error) {
	var out []*gcFunc
	byName := make(map[string]*gcFunc)
	for _, f := range def.Files {
		for _, decl := range f.Decls {
			fd, ok := decl.(*ast.FuncDecl)
			if !ok {
				continue
			}
			at := posOf(def.Fset, def.SrcDir, fd.Pos())
			if fd.Recv != nil {
				return nil, nil, unsupported(at, "方法（GC PoC 只支持普通函数）")
			}
			if fd.Type.TypeParams != nil {
				return nil, nil, unsupported(at, "泛型函数（GC PoC 不支持）")
			}
			if fd.Body == nil {
				return nil, nil, unsupported(at, "无函数体的函数声明")
			}
			gf := &gcFunc{Name: fd.Name.Name, At: at, IsMain: fd.Name.Name == "main", Body: fd.Body}
			if fd.Type.Params != nil {
				for _, fl := range fd.Type.Params.List {
					pt := def.Info.TypeOf(fl.Type)
					if pt == nil {
						return nil, nil, unsupported(at, "无法确定参数类型")
					}
					if len(fl.Names) == 0 {
						return nil, nil, unsupported(at, "未命名参数（GC PoC 要求参数命名）")
					}
					for _, n := range fl.Names {
						var v *types.Var
						if obj, ok := def.Info.Defs[n].(*types.Var); ok {
							v = obj
						}
						gf.Params = append(gf.Params, gcParam{Name: n.Name, At: posOf(def.Fset, def.SrcDir, n.Pos()), Type: pt, Var: v})
					}
				}
			}
			if fd.Type.Results != nil {
				if len(fd.Type.Results.List) != 1 || len(fd.Type.Results.List[0].Names) > 0 {
					return nil, nil, unsupported(at, "多返回值或命名返回值（GC PoC 只支持 0/1 个返回值）")
				}
				gf.Result = def.Info.TypeOf(fd.Type.Results.List[0].Type)
				if gf.Result == nil {
					return nil, nil, unsupported(at, "无法确定返回值类型")
				}
			}
			if _, dup := byName[gf.Name]; dup {
				return nil, nil, unsupported(at, "重复的函数 %s", gf.Name)
			}
			out = append(out, gf)
			byName[gf.Name] = gf
		}
	}
	return out, byName, nil
}

// ---------- 分类分析 ----------

func gcIsPtrType(t types.Type) bool {
	_, ok := types.Unalias(t).(*types.Pointer)
	return ok
}

// gcAnalyze 做一次变量级策略分析：
//  1. 扫描每个函数，收集「传参 / 返回 / 闭包捕获 / 字段 move / for 内指针」种子；
//  2. 对「调用点接收变量是否共享」与「函数返回是否共享」做不动点传播；
//  3. 落定 M3 move / M5 arena 判定。
func gcAnalyze(def *Project, funcs []*gcFunc) (*gcAnalysis, error) {
	a := newGCAnalysis()
	for _, fn := range funcs {
		a.scanFunc(def, fn)
	}

	// 不动点：调用点变量 <-> 函数返回策略互相传播。
	for round := 0; round < 8; round++ {
		changed := false
		for name, rets := range a.returnVars {
			if a.sharedFunc[name] {
				// 反向传播：函数返回必须 shared -> 其返回的局部变量也 shared。
				for _, v := range rets {
					if !a.sharedVars[v] {
						a.sharedVars[v] = true
						changed = true
					}
				}
				continue
			}
			for _, v := range rets {
				if a.sharedVars[v] {
					a.sharedFunc[name] = true
					changed = true
					break
				}
			}
		}
		for name := range a.retParams {
			if !a.sharedFunc[name] {
				a.sharedFunc[name] = true
				changed = true
			}
		}
		for v, name := range a.callOf {
			if a.sharedVars[v] && !a.sharedFunc[name] {
				a.sharedFunc[name] = true
				changed = true
			}
			if a.sharedFunc[name] && !a.sharedVars[v] {
				a.sharedVars[v] = true
				changed = true
			}
		}
		if !changed {
			break
		}
	}

	// M3：复合字面量字段值之后不再使用 -> move 进字段（所有权移入父对象）。
	for v, at := range a.moveAt {
		if a.sharedVars[v] {
			return nil, unsupported(posOf(def.Fset, def.SrcDir, at), "M4 共享指针存入 struct 字段（PoC 只支持 M3 move 进 unique_ptr 字段）")
		}
		if a.lastUse[v] <= at {
			a.movedVars[v] = true
		} else {
			a.sharedVars[v] = true
		}
	}

	// M5：for 循环体内、不共享、不返回、不 move 的指针 -> arena。
	for v := range a.forCand {
		if a.sharedVars[v] || a.returned[v] || a.movedVars[v] {
			continue
		}
		a.arenaVars[v] = true
		if fn := a.varFunc[v]; fn != "" {
			a.arenaFunc[fn] = true
		}
	}
	return a, nil
}

func (a *gcAnalysis) scanFunc(def *Project, fn *gcFunc) {
	params := make(map[*types.Var]bool, len(fn.Params))
	for _, p := range fn.Params {
		if p.Var != nil {
			params[p.Var] = true
			a.varFunc[p.Var] = fn.Name
		}
	}
	a.scanStmt(def, fn, fn.Body, false, params)
	ast.Inspect(fn.Body, func(n ast.Node) bool {
		id, ok := n.(*ast.Ident)
		if !ok {
			return true
		}
		obj, ok := def.Info.Uses[id].(*types.Var)
		if !ok {
			return true
		}
		if id.Pos() > a.lastUse[obj] {
			a.lastUse[obj] = id.Pos()
		}
		return true
	})
}

func (a *gcAnalysis) scanStmt(def *Project, fn *gcFunc, s ast.Stmt, inFor bool, params map[*types.Var]bool) {
	switch x := s.(type) {
	case *ast.AssignStmt:
		if x.Tok == token.DEFINE && len(x.Lhs) == 1 && len(x.Rhs) == 1 {
			if id, ok := x.Lhs[0].(*ast.Ident); ok {
				if obj, ok := def.Info.Defs[id].(*types.Var); ok {
					a.varFunc[obj] = fn.Name
					a.scanRHS(def, fn, x.Rhs[0], obj, inFor, params)
				}
			}
		}
		// 字段赋值 *T = 指针变量：多持有者 -> M4。
		if len(x.Lhs) == 1 && len(x.Rhs) == 1 {
			if sel, ok := x.Lhs[0].(*ast.SelectorExpr); ok {
				if ft := def.Info.TypeOf(sel); gcIsPtrType(ft) {
					if id, ok := x.Rhs[0].(*ast.Ident); ok {
						if obj, ok := def.Info.Uses[id].(*types.Var); ok {
							a.sharedVars[obj] = true
						}
					}
				}
			}
			a.scanExpr(def, fn, x.Rhs[0], inFor, params)
		}
	case *ast.ExprStmt:
		a.scanExpr(def, fn, x.X, inFor, params)
	case *ast.ReturnStmt:
		if len(x.Results) == 1 {
			if id, ok := x.Results[0].(*ast.Ident); ok {
				if obj, ok := def.Info.Uses[id].(*types.Var); ok {
					a.returned[obj] = true
					if params[obj] {
						a.retParams[fn.Name] = true
						a.sharedVars[obj] = true
					}
					a.returnVars[fn.Name] = append(a.returnVars[fn.Name], obj)
				}
			}
			a.scanExpr(def, fn, x.Results[0], inFor, params)
		}
	case *ast.IfStmt:
		if x.Init != nil {
			a.scanStmt(def, fn, x.Init, inFor, params)
		}
		a.scanExpr(def, fn, x.Cond, inFor, params)
		a.scanStmt(def, fn, x.Body, inFor, params)
		if x.Else != nil {
			a.scanStmt(def, fn, x.Else, inFor, params)
		}
	case *ast.ForStmt:
		if x.Init != nil {
			a.scanStmt(def, fn, x.Init, inFor, params)
		}
		if x.Cond != nil {
			a.scanExpr(def, fn, x.Cond, inFor, params)
		}
		if x.Post != nil {
			a.scanStmt(def, fn, x.Post, inFor, params)
		}
		a.scanStmt(def, fn, x.Body, true, params)
	case *ast.BlockStmt:
		for _, st := range x.List {
			a.scanStmt(def, fn, st, inFor, params)
		}
	case *ast.DeclStmt:
		gd, ok := x.Decl.(*ast.GenDecl)
		if !ok || gd.Tok != token.VAR {
			return
		}
		for _, spec := range gd.Specs {
			vs, ok := spec.(*ast.ValueSpec)
			if !ok {
				continue
			}
			for i, id := range vs.Names {
				if obj, ok := def.Info.Defs[id].(*types.Var); ok {
					a.varFunc[obj] = fn.Name
					if len(vs.Values) > i {
						a.scanRHS(def, fn, vs.Values[i], obj, inFor, params)
					}
				}
			}
		}
	case *ast.EmptyStmt:
	}
}

// scanRHS 记录 := / var 右侧的分配形态与函数调用来源。
func (a *gcAnalysis) scanRHS(def *Project, fn *gcFunc, e ast.Expr, obj *types.Var, inFor bool, params map[*types.Var]bool) {
	switch x := e.(type) {
	case *ast.FuncLit:
		a.scanFuncLit(def, x)
	case *ast.CallExpr:
		if id, ok := x.Fun.(*ast.Ident); ok {
			if _, isFunc := def.Info.Uses[id].(*types.Func); isFunc {
				a.callOf[obj] = id.Name
			}
		}
		a.scanExpr(def, fn, e, inFor, params)
	case *ast.UnaryExpr:
		if x.Op == token.AND && gcIsPtrType(obj.Type()) && inFor {
			a.forCand[obj] = true
		}
		a.scanExpr(def, fn, x.X, inFor, params)
	default:
		a.scanExpr(def, fn, e, inFor, params)
	}
}

func (a *gcAnalysis) scanExpr(def *Project, fn *gcFunc, e ast.Expr, inFor bool, params map[*types.Var]bool) {
	switch x := e.(type) {
	case *ast.CallExpr:
		for _, arg := range x.Args {
			if id, ok := arg.(*ast.Ident); ok && id.Name != "nil" {
				if obj, ok := def.Info.Uses[id].(*types.Var); ok && gcIsPtrType(obj.Type()) {
					// 指针跨函数边界：M4 保守共享。
					a.sharedVars[obj] = true
				}
			}
			a.scanExpr(def, fn, arg, inFor, params)
		}
		if lit, ok := x.Fun.(*ast.FuncLit); ok {
			a.scanFuncLit(def, lit)
		}
	case *ast.FuncLit:
		a.scanFuncLit(def, x)
	case *ast.UnaryExpr:
		a.scanExpr(def, fn, x.X, inFor, params)
	case *ast.BinaryExpr:
		a.scanExpr(def, fn, x.X, inFor, params)
		a.scanExpr(def, fn, x.Y, inFor, params)
	case *ast.ParenExpr:
		a.scanExpr(def, fn, x.X, inFor, params)
	case *ast.SelectorExpr:
		a.scanExpr(def, fn, x.X, inFor, params)
	case *ast.CompositeLit:
		for _, el := range x.Elts {
			kv, ok := el.(*ast.KeyValueExpr)
			if !ok {
				a.scanExpr(def, fn, el, inFor, params)
				continue
			}
			// struct 字段 *T 的值是局部指针变量 -> move 候选（M3）。
			if ft := def.Info.TypeOf(kv.Key); ft != nil && gcIsPtrType(ft) {
				if id, ok := kv.Value.(*ast.Ident); ok {
					if obj, ok := def.Info.Uses[id].(*types.Var); ok && gcIsPtrType(obj.Type()) {
						a.moveAt[obj] = id.Pos()
					}
				}
			}
			a.scanExpr(def, fn, kv.Value, inFor, params)
		}
	}
}

// scanFuncLit 区分只读捕获（值拷贝）与写捕获（M4 shared）。
func (a *gcAnalysis) scanFuncLit(def *Project, lit *ast.FuncLit) {
	writes := map[*types.Var]bool{}
	reads := map[*types.Var]bool{}
	ast.Inspect(lit.Body, func(n ast.Node) bool {
		switch x := n.(type) {
		case *ast.AssignStmt:
			for _, lhs := range x.Lhs {
				id, ok := lhs.(*ast.Ident)
				if !ok {
					continue
				}
				if obj, ok := def.Info.Uses[id].(*types.Var); ok && obj.Pos() < lit.Pos() {
					writes[obj] = true
				}
			}
		case *ast.Ident:
			if obj, ok := def.Info.Uses[x].(*types.Var); ok && obj.Pos() < lit.Pos() {
				reads[obj] = true
			}
		}
		return true
	})
	for v := range writes {
		delete(reads, v)
		a.sharedVars[v] = true
		if !gcIsPtrType(v.Type()) {
			a.boxedVars[v] = true
		}
	}
	// 只读捕获的指针仍共享对象（只是本闭包不写），必须 shared_ptr 拷贝。
	for v := range reads {
		if gcIsPtrType(v.Type()) {
			a.sharedVars[v] = true
		}
	}
	a.writeCaps[lit] = writes
	a.readCaps[lit] = reads
}

// ---------- 类型映射 ----------

// gcPtrElem 返回 *本包struct 的元素名；不满足返回 false。
func gcPtrElem(t types.Type, pkgPath string) (string, bool) {
	ptr, ok := types.Unalias(t).(*types.Pointer)
	if !ok {
		return "", false
	}
	named, ok := types.Unalias(ptr.Elem()).(*types.Named)
	if !ok {
		return "", false
	}
	if _, ok := named.Underlying().(*types.Struct); !ok {
		return "", false
	}
	if obj := named.Obj(); obj.Pkg() != nil && obj.Pkg().Path() == pkgPath {
		return obj.Name(), true
	}
	return "", false
}

// gcValueType 是值类型映射（不含指针语义）：M1/M2 的栈值、参数与返回值中的非指针。
func gcValueType(t types.Type, at Pos, pkgPath string) (string, error) {
	if t == nil {
		return "", unsupported(at, "无法确定类型")
	}
	switch tt := types.Unalias(t).(type) {
	case *types.Named:
		obj := tt.Obj()
		if _, ok := tt.Underlying().(*types.Struct); !ok {
			return "", unsupported(at, "命名类型 %s（GC PoC 只支持 struct）", typeName(t))
		}
		if obj.Pkg() == nil || obj.Pkg().Path() != pkgPath {
			return "", unsupported(at, "跨包类型 %s（GC PoC 只支持本包 struct）", typeName(t))
		}
		return obj.Name(), nil
	case *types.Pointer:
		named, ok := gcPtrElem(t, pkgPath)
		if !ok {
			return "", unsupported(at, "指针类型 %s（GC PoC 只支持 *本包struct）", typeName(t))
		}
		return "std::shared_ptr<" + named + ">", nil
	case *types.Signature:
		return gcFuncSigType(tt, at, pkgPath)
	case *types.Basic:
		switch tt.Kind() {
		case types.Bool, types.UntypedBool:
			return "bool", nil
		case types.Int, types.Int64, types.UntypedInt:
			return "std::int64_t", nil
		case types.Int32:
			return "std::int32_t", nil
		case types.Uint8:
			return "std::uint8_t", nil
		case types.Uint64:
			return "std::uint64_t", nil
		case types.Float64, types.UntypedFloat:
			return "double", nil
		case types.String, types.UntypedString:
			return "std::string", nil
		default:
			return "", unsupported(at, "基本类型 %s（GC PoC 不支持）", tt.Name())
		}
	default:
		return "", unsupported(at, "类型 %s（GC PoC 只支持基础类型、*struct 与 func）", typeName(t))
	}
}

// gcParamType 是函数参数类型：指针按 M4 借用/共享统一 shared_ptr（PoC 不做借用参数，
// 避免「参数被存储/返回」时的所有权歧义；借用优化留待后续）。
func gcParamType(t types.Type, at Pos, pkgPath string) (string, error) {
	if named, ok := gcPtrElem(t, pkgPath); ok {
		return "std::shared_ptr<" + named + ">", nil
	}
	return gcValueType(t, at, pkgPath)
}

func gcFuncSigType(sig *types.Signature, at Pos, pkgPath string) (string, error) {
	if sig.Results().Len() > 1 {
		return "", unsupported(at, "多返回值函数类型（GC PoC 只支持 0/1 个）")
	}
	params := make([]string, 0, sig.Params().Len())
	for i := 0; i < sig.Params().Len(); i++ {
		p, err := gcParamType(sig.Params().At(i).Type(), at, pkgPath)
		if err != nil {
			return "", err
		}
		params = append(params, p)
	}
	ret := "void"
	if sig.Results().Len() == 1 {
		r, err := gcValueType(sig.Results().At(0).Type(), at, pkgPath)
		if err != nil {
			return "", err
		}
		ret = r
	}
	return "std::function<" + ret + "(" + strings.Join(params, ", ") + ")>", nil
}

// gcFieldType：struct 的 *T 字段一律 M3 内联 std::unique_ptr<T>（move 进入）。
func gcFieldType(t types.Type, at Pos, pkgPath string) (string, error) {
	if named, ok := gcPtrElem(t, pkgPath); ok {
		return "std::unique_ptr<" + named + ">", nil
	}
	return gcValueType(t, at, pkgPath)
}

func gcZero(t types.Type, pkgPath string) string {
	if t == nil {
		return "{}"
	}
	switch tt := types.Unalias(t).(type) {
	case *types.Pointer:
		return "nullptr"
	case *types.Named:
		return tt.Obj().Name() + "{}"
	case *types.Basic:
		switch tt.Kind() {
		case types.Bool, types.UntypedBool:
			return "false"
		case types.String, types.UntypedString:
			return "std::string()"
		case types.Float64, types.UntypedFloat:
			return "0.0"
		default:
			return "0"
		}
	default:
		return "{}"
	}
}

func gcFuncName(fn *gcFunc) string {
	if fn.IsMain {
		return "go_main"
	}
	return cppIdent(fn.Name)
}

// gcResultType：返回 *T 时按分析结果 shared（M4）/unique（M3）。
func gcResultType(fn *gcFunc, pkgPath string, ana *gcAnalysis) (string, error) {
	if fn.Result == nil {
		return "void", nil
	}
	if named, ok := gcPtrElem(fn.Result, pkgPath); ok {
		if ana != nil && ana.sharedFunc[fn.Name] {
			return "std::shared_ptr<" + named + ">", nil
		}
		return "std::unique_ptr<" + named + ">", nil
	}
	return gcValueType(fn.Result, fn.At, pkgPath)
}

func gcDecl(fn *gcFunc, pkgPath string, ana *gcAnalysis) (string, error) {
	params := make([]string, 0, len(fn.Params))
	for _, p := range fn.Params {
		t, err := gcParamType(p.Type, p.At, pkgPath)
		if err != nil {
			return "", err
		}
		params = append(params, t+" "+cppIdent(p.Name))
	}
	ret, err := gcResultType(fn, pkgPath, ana)
	if err != nil {
		return "", err
	}
	return fmt.Sprintf("%s %s(%s)", ret, gcFuncName(fn), strings.Join(params, ", ")), nil
}

// gcBuildSource 生成单文件 C++（含 struct/函数/go_main/main 包装）。
func gcBuildSource(def *Project, structs []*gcStruct, byName map[string]*gcStruct, funcs []*gcFunc, byFunc map[string]*gcFunc, ana *gcAnalysis) (string, error) {
	ns := "g2c_" + sanitizeIdent(def.Name)
	hasMain := false
	for _, fn := range funcs {
		if fn.IsMain {
			hasMain = true
		}
	}

	var b strings.Builder
	fmt.Fprintf(&b, "// 由 tools/go2cpp-transpile -gc-model 生成，请勿手改。\n")
	fmt.Fprintf(&b, "// 源包: %s\n", def.ImportPath)
	fmt.Fprintf(&b, "// 所有权模型: %s（分类分派）\n", GCModelClassified)
	fmt.Fprintf(&b, "//   M1/M2 不逃逸局部值 -> 栈上值语义（0 分配、0 RC）\n")
	fmt.Fprintf(&b, "//   M3 逃逸单所有者 -> std::unique_ptr（无 RC；进字段时 std::move）\n")
	if len(ana.sharedVars) > 0 || len(ana.boxedVars) > 0 || len(ana.sharedFunc) > 0 {
		fmt.Fprintf(&b, "//   M4 共享（闭包写捕获/跨函数边界）-> std::shared_ptr（仅此处 RC）\n")
	} else {
		fmt.Fprintf(&b, "//   M4 共享（闭包写捕获/跨函数边界）-> 本包无写捕获/共享：只读捕获按值拷贝（0 分配）\n")
	}
	fmt.Fprintf(&b, "//   M5 循环内批量 -> std::pmr::monotonic_buffer_resource（scope 结束整体释放）\n")
	fmt.Fprintf(&b, "//   M9 循环引用 -> 生成期拒绝（//go2cpp:weak 标注解析未实现）\n")
	fmt.Fprintf(&b, "#include <cstdint>\n#include <functional>\n#include <iostream>\n#include <memory>\n#include <memory_resource>\n#include <string>\n\n")
	fmt.Fprintf(&b, "namespace %s {\n\n", ns)

	for _, st := range structs {
		fmt.Fprintf(&b, "struct %s {\n", st.Name)
		for _, f := range st.Fields {
			ft, err := gcFieldType(f.Type, f.At, def.ImportPath)
			if err != nil {
				return "", err
			}
			hint := ""
			if gcIsPtrType(f.Type) {
				hint = "  // M3 内联字段：unique_ptr，move 进入"
			}
			fmt.Fprintf(&b, "  %s %s;%s\n", ft, cppIdent(f.Name), hint)
		}
		fmt.Fprintf(&b, "};\n\n")
	}

	// 前置声明：main 可能调用定义在其后的函数。
	for _, fn := range funcs {
		decl, err := gcDecl(fn, def.ImportPath, ana)
		if err != nil {
			return "", err
		}
		fmt.Fprintf(&b, "%s;\n", decl)
	}
	fmt.Fprintf(&b, "\n")

	l := &gcLower{b: &b, def: def, structs: byName, funcs: byFunc, ana: ana}
	for _, fn := range funcs {
		decl, err := gcDecl(fn, def.ImportPath, ana)
		if err != nil {
			return "", err
		}
		fmt.Fprintf(&b, "%s {\n", decl)
		l.indent = 1
		l.curFunc = fn
		l.boxed = ana.boxedVars
		if ana.arenaFunc[fn.Name] {
			l.emitf("std::pmr::monotonic_buffer_resource arena;  // M5 arena：所有批量对象在函数 scope 末整体释放（trivial 类型不调析构）")
		}
		if err := l.block(fn.Body); err != nil {
			return "", err
		}
		fmt.Fprintf(&b, "}\n\n")
	}

	fmt.Fprintf(&b, "}  // namespace %s\n\n", ns)
	if hasMain {
		fmt.Fprintf(&b, "int main() {\n  %s::go_main();\n  return 0;\n}\n", ns)
	}
	return b.String(), nil
}

// gcLower 是分类模型的最小 lowering 状态。
type gcLower struct {
	b       *strings.Builder
	indent  int
	def     *Project
	structs map[string]*gcStruct
	funcs   map[string]*gcFunc
	ana     *gcAnalysis
	curFunc *gcFunc
	// boxed 是当前 lambda 内需要 (*x) 读写的写捕获标量。
	boxed map[*types.Var]bool
}

func (l *gcLower) emitf(format string, args ...any) {
	for i := 0; i < l.indent; i++ {
		l.b.WriteString("  ")
	}
	fmt.Fprintf(l.b, format, args...)
	l.b.WriteString("\n")
}

func (l *gcLower) block(b *ast.BlockStmt) error {
	if b == nil {
		return nil
	}
	for _, s := range b.List {
		if err := l.stmt(s); err != nil {
			return err
		}
	}
	return nil
}

func (l *gcLower) stmt(s ast.Stmt) error {
	switch x := s.(type) {
	case *ast.AssignStmt:
		return l.assign(x)
	case *ast.ExprStmt:
		return l.exprStmt(x)
	case *ast.ReturnStmt:
		return l.returnStmt(x)
	case *ast.IfStmt:
		return l.ifStmt(x)
	case *ast.ForStmt:
		return l.forStmt(x)
	case *ast.BlockStmt:
		l.emitf("{")
		l.indent++
		if err := l.block(x); err != nil {
			return err
		}
		l.indent--
		l.emitf("}")
		return nil
	case *ast.DeclStmt:
		return l.declStmt(x)
	case *ast.EmptyStmt:
		return nil
	default:
		return unsupported(l.pos(s), "语句 %T（GC PoC 未覆盖）", s)
	}
}

// varMode 给出变量级策略；分析未标记的指针按 M3 unique（编译器会拒绝错误的拷贝）。
func (l *gcLower) varMode(v *types.Var) gcVarMode {
	if v == nil {
		return gcModeValue
	}
	switch {
	case l.ana.boxedVars[v]:
		return gcModeBoxed
	case l.ana.arenaVars[v]:
		return gcModeArena
	case l.ana.sharedVars[v]:
		return gcModeShared
	case l.ana.movedVars[v]:
		return gcModeUnique
	}
	if gcIsPtrType(v.Type()) {
		return gcModeUnique
	}
	return gcModeValue
}

func (l *gcLower) assign(s *ast.AssignStmt) error {
	if len(s.Lhs) != 1 || len(s.Rhs) != 1 {
		return unsupported(l.pos(s), "多值赋值（GC PoC 只支持单值）")
	}
	if s.Tok == token.DEFINE {
		id, ok := s.Lhs[0].(*ast.Ident)
		if !ok {
			return unsupported(l.pos(s.Lhs[0]), ":= 左侧必须是新变量")
		}
		if id.Name == "_" {
			return unsupported(l.pos(id), "空白标识符 _（GC PoC 不支持）")
		}
		obj, _ := l.def.Info.Defs[id].(*types.Var)
		mode := l.varMode(obj)
		rhs, err := l.allocExpr(s.Rhs[0], obj, mode)
		if err != nil {
			return err
		}
		name := cppIdent(id.Name)
		if mode == gcModeBoxed {
			vt, err := gcValueType(obj.Type(), l.pos(id), l.def.ImportPath)
			if err != nil {
				return err
			}
			l.emitf("std::shared_ptr<%s> %s = std::make_shared<%s>(%s);  // %s", vt, name, vt, rhs, mode.note())
			return nil
		}
		// 显式 C++ 类型：Go 的 int 是 64 位，auto 会退化为 32 位 int。
		typ, err := l.varCppType(obj.Type(), mode)
		if err != nil {
			return err
		}
		l.emitf("%s %s = %s;  // %s", typ, name, rhs, mode.note())
		return nil
	}
	lhs, err := l.lvalue(s.Lhs[0])
	if err != nil {
		return err
	}
	op := s.Tok.String()
	switch s.Tok {
	case token.ASSIGN, token.ADD_ASSIGN, token.SUB_ASSIGN, token.MUL_ASSIGN, token.QUO_ASSIGN:
	default:
		return unsupported(l.pos(s), "赋值运算符 %s（GC PoC 未覆盖）", op)
	}
	rhs, err := l.expr(s.Rhs[0], gcModeValue)
	if err != nil {
		return err
	}
	l.emitf("%s %s %s;", lhs, op, rhs)
	return nil
}

func (l *gcLower) lvalue(e ast.Expr) (string, error) {
	switch x := e.(type) {
	case *ast.Ident:
		if x.Name == "_" {
			return "", unsupported(l.pos(x), "空白标识符 _ 不能作为赋值目标")
		}
		if obj, ok := l.def.Info.Uses[x].(*types.Var); ok && l.boxed[obj] {
			return "(*" + cppIdent(x.Name) + ")", nil
		}
		return cppIdent(x.Name), nil
	case *ast.SelectorExpr:
		return l.selector(x)
	default:
		return "", unsupported(l.pos(e), "赋值目标 %T（GC PoC 只支持变量与字段）", e)
	}
}

// selector 生成字段访问：指针接收者用 ->，值接收者用 .。
func (l *gcLower) selector(x *ast.SelectorExpr) (string, error) {
	recv, err := l.expr(x.X, gcModeValue)
	if err != nil {
		return "", err
	}
	rt := l.def.Info.TypeOf(x.X)
	if _, isPtr := types.Unalias(rt).(*types.Pointer); isPtr {
		return "(" + recv + ")->" + cppIdent(x.Sel.Name), nil
	}
	return "(" + recv + ")." + cppIdent(x.Sel.Name), nil
}

func (l *gcLower) exprStmt(s *ast.ExprStmt) error {
	call, ok := s.X.(*ast.CallExpr)
	if !ok {
		return unsupported(l.pos(s), "表达式语句 %T（GC PoC 只支持函数调用）", s.X)
	}
	if id, ok := call.Fun.(*ast.Ident); ok && (id.Name == "println" || id.Name == "print") {
		return l.printCall(call, id.Name)
	}
	code, err := l.call(call)
	if err != nil {
		return err
	}
	l.emitf("%s;", code)
	return nil
}

// printCall 生成 stderr 输出。Go 的 println 参数以空格分隔、末尾换行；
// bool 必须显式映射为 true/false（iostream 默认输出 1/0）。
func (l *gcLower) printCall(c *ast.CallExpr, builtin string) error {
	if len(c.Args) == 0 {
		l.emitf("std::cerr << \"\\n\";")
		return nil
	}
	parts := make([]string, 0, len(c.Args))
	for _, a := range c.Args {
		code, err := l.expr(a, gcModeValue)
		if err != nil {
			return err
		}
		if isGoBool(l.def.Info.TypeOf(a)) {
			code = "((" + code + ") ? \"true\" : \"false\")"
		}
		parts = append(parts, code)
	}
	sep := " << \" \" << "
	if builtin == "print" {
		sep = " << "
	}
	l.emitf("std::cerr << %s << \"\\n\";", strings.Join(parts, sep))
	return nil
}

func isGoBool(t types.Type) bool {
	b, ok := types.Unalias(t).(*types.Basic)
	return ok && b.Info()&types.IsBoolean != 0
}

func (l *gcLower) returnStmt(s *ast.ReturnStmt) error {
	switch len(s.Results) {
	case 0:
		l.emitf("return;")
		return nil
	case 1:
		// 返回新对象（&T{...} / new(T)）：按函数返回策略 shared/unique。
		if named, init, ok, err := l.gcAllocLit(s.Results[0]); err != nil {
			return err
		} else if ok {
			mode := gcModeUnique
			if l.ana.sharedFunc[l.curFunc.Name] {
				mode = gcModeShared
			}
			code := gcMakeAlloc(mode, named, init)
			l.emitf("return %s;  // %s", code, modeNoteResult(mode))
			return nil
		}
		code, err := l.expr(s.Results[0], gcModeValue)
		if err != nil {
			return err
		}
		l.emitf("return %s;", code)
		return nil
	default:
		return unsupported(l.pos(s), "多返回值（GC PoC 只支持 0/1 个）")
	}
}

func modeNoteResult(mode gcVarMode) string {
	if mode == gcModeShared {
		return "M4 返回共享对象：shared_ptr"
	}
	return "M3 返回单所有者：unique_ptr（move 返回）"
}

func (l *gcLower) ifStmt(s *ast.IfStmt) error {
	if s.Init != nil {
		l.emitf("{")
		l.indent++
		if err := l.stmt(s.Init); err != nil {
			return err
		}
	}
	cond, err := l.expr(s.Cond, gcModeValue)
	if err != nil {
		return err
	}
	l.emitf("if (%s) {", cond)
	l.indent++
	if err := l.block(s.Body); err != nil {
		return err
	}
	l.indent--
	if s.Else != nil {
		l.emitf("} else {")
		l.indent++
		if err := l.stmt(s.Else); err != nil {
			return err
		}
		l.indent--
		l.emitf("}")
	} else {
		l.emitf("}")
	}
	if s.Init != nil {
		l.indent--
		l.emitf("}")
	}
	return nil
}

// forStmt 只支持 Init/Cond/Post 齐全的三段式（M5 用例的形态）。
func (l *gcLower) forStmt(s *ast.ForStmt) error {
	if s.Init == nil || s.Cond == nil || s.Post == nil {
		return unsupported(l.pos(s), "for 语句缺少 Init/Cond/Post（GC PoC 只支持三段式）")
	}
	init, err := l.forClause(s.Init)
	if err != nil {
		return err
	}
	cond, err := l.expr(s.Cond, gcModeValue)
	if err != nil {
		return err
	}
	post, err := l.forClause(s.Post)
	if err != nil {
		return err
	}
	l.emitf("for (%s; %s; %s) {", init, cond, post)
	l.indent++
	if err := l.block(s.Body); err != nil {
		return err
	}
	l.indent--
	l.emitf("}")
	return nil
}

func (l *gcLower) forClause(s ast.Stmt) (string, error) {
	as, ok := s.(*ast.AssignStmt)
	if !ok || len(as.Lhs) != 1 || len(as.Rhs) != 1 {
		return "", unsupported(l.pos(s), "for 子句 %T（GC PoC 只支持单值赋值）", s)
	}
	if as.Tok == token.DEFINE {
		id, ok := as.Lhs[0].(*ast.Ident)
		if !ok {
			return "", unsupported(l.pos(as), "for 初始化左侧必须是标识符")
		}
		obj, _ := l.def.Info.Defs[id].(*types.Var)
		vt, err := gcValueType(obj.Type(), l.pos(id), l.def.ImportPath)
		if err != nil {
			return "", err
		}
		rhs, err := l.expr(as.Rhs[0], gcModeValue)
		if err != nil {
			return "", err
		}
		return vt + " " + cppIdent(id.Name) + " = " + rhs, nil
	}
	lhs, err := l.lvalue(as.Lhs[0])
	if err != nil {
		return "", err
	}
	rhs, err := l.expr(as.Rhs[0], gcModeValue)
	if err != nil {
		return "", err
	}
	return lhs + " " + as.Tok.String() + " " + rhs, nil
}

func (l *gcLower) declStmt(s *ast.DeclStmt) error {
	gd, ok := s.Decl.(*ast.GenDecl)
	if !ok || gd.Tok != token.VAR {
		return unsupported(l.pos(s), "非 var 声明语句（GC PoC 未覆盖）")
	}
	for _, spec := range gd.Specs {
		vs, ok := spec.(*ast.ValueSpec)
		if !ok {
			return unsupported(l.pos(spec), "非 ValueSpec 的 var 声明")
		}
		for i, n := range vs.Names {
			if n.Name == "_" {
				return unsupported(l.pos(n), "空白标识符 _（GC PoC 不支持）")
			}
			obj := l.def.Info.Defs[n]
			if obj == nil {
				return unsupported(l.pos(n), "无法确定 var 变量 %s 的类型", n.Name)
			}
			v, _ := obj.(*types.Var)
			mode := l.varMode(v)
			typ, err := l.varCppType(obj.Type(), mode)
			if err != nil {
				return err
			}
			if len(vs.Values) > i {
				code, err := l.allocExpr(vs.Values[i], v, mode)
				if err != nil {
					return err
				}
				if mode == gcModeBoxed {
					vt, err := gcValueType(obj.Type(), l.pos(n), l.def.ImportPath)
					if err != nil {
						return err
					}
					code = "std::make_shared<" + vt + ">(" + code + ")"
				}
				l.emitf("%s %s = %s;  // %s", typ, cppIdent(n.Name), code, mode.note())
				continue
			}
			l.emitf("%s %s{};", typ, cppIdent(n.Name))
		}
	}
	return nil
}

// varCppType 按变量模式给 C++ 类型：shared/unique/boxed 为指针或智能指针，其余值类型。
func (l *gcLower) varCppType(t types.Type, mode gcVarMode) (string, error) {
	at := Pos{}
	if l.curFunc != nil {
		at = l.curFunc.At
	}
	switch mode {
	case gcModeShared:
		if named, ok := gcPtrElem(t, l.def.ImportPath); ok {
			return "std::shared_ptr<" + named + ">", nil
		}
		return gcValueType(t, at, l.def.ImportPath)
	case gcModeBoxed:
		vt, err := gcValueType(t, at, l.def.ImportPath)
		if err != nil {
			return "", err
		}
		return "std::shared_ptr<" + vt + ">", nil
	case gcModeUnique:
		if named, ok := gcPtrElem(t, l.def.ImportPath); ok {
			return "std::unique_ptr<" + named + ">", nil
		}
		return gcValueType(t, at, l.def.ImportPath)
	case gcModeArena:
		if named, ok := gcPtrElem(t, l.def.ImportPath); ok {
			return named + "*", nil
		}
		return gcValueType(t, at, l.def.ImportPath)
	default:
		return gcValueType(t, at, l.def.ImportPath)
	}
}

// gcAllocLit 识别 &T{...} / new(T)，返回元素名与初始化参数（C++ 表达式）。
func (l *gcLower) gcAllocLit(e ast.Expr) (named, init string, ok bool, err error) {
	switch x := e.(type) {
	case *ast.UnaryExpr:
		if x.Op != token.AND {
			return "", "", false, nil
		}
		cl, isLit := x.X.(*ast.CompositeLit)
		if !isLit {
			return "", "", false, nil
		}
		n, isPtr := gcPtrElem(l.def.Info.TypeOf(e), l.def.ImportPath)
		if !isPtr {
			return "", "", false, nil
		}
		st := l.structs[n]
		if st == nil {
			return "", "", false, nil
		}
		body, err := l.structBody(cl, st)
		if err != nil {
			return "", "", false, err
		}
		return n, n + "{" + body + "}", true, nil
	case *ast.CallExpr:
		id, isID := x.Fun.(*ast.Ident)
		if !isID || id.Name != "new" || len(x.Args) != 1 {
			return "", "", false, nil
		}
		n, isPtr := gcPtrElem(l.def.Info.TypeOf(e), l.def.ImportPath)
		if !isPtr {
			return "", "", false, nil
		}
		if l.structs[n] == nil {
			return "", "", false, nil
		}
		return n, n + "{}", true, nil
	}
	return "", "", false, nil
}

func gcMakeAlloc(mode gcVarMode, named, init string) string {
	switch mode {
	case gcModeShared:
		return "std::make_shared<" + named + ">(" + init + ")"
	case gcModeArena:
		return "std::pmr::polymorphic_allocator<" + named + ">(&arena).new_object<" + named + ">(" + init + ")"
	default:
		return "std::make_unique<" + named + ">(" + init + ")"
	}
}

// allocExpr 生成变量初始化：分配字面量按变量模式（M3/M4/M5），其余走普通表达式。
func (l *gcLower) allocExpr(e ast.Expr, v *types.Var, mode gcVarMode) (string, error) {
	if named, init, ok, err := l.gcAllocLit(e); err != nil {
		return "", err
	} else if ok {
		if mode == gcModeArena {
			if err := l.checkTrivial(named, e); err != nil {
				return "", err
			}
		}
		return gcMakeAlloc(mode, named, init), nil
	}
	return l.expr(e, mode)
}

// checkTrivial：arena 不调用析构，只允许无指针/无 string 的 trivial struct。
func (l *gcLower) checkTrivial(named string, at ast.Node) error {
	st := l.structs[named]
	if st == nil {
		return unsupported(l.pos(at), "未知 struct %s", named)
	}
	for _, f := range st.Fields {
		switch tt := types.Unalias(f.Type).(type) {
		case *types.Basic:
			if tt.Kind() == types.String || tt.Kind() == types.UntypedString {
				return unsupported(l.pos(at), "M5 arena 不支持含 string 字段的 struct %s（arena 不调析构会泄漏）", named)
			}
		case *types.Named:
			if _, ok := tt.Underlying().(*types.Struct); ok {
				if err := l.checkTrivial(tt.Obj().Name(), at); err != nil {
					return err
				}
			} else {
				return unsupported(l.pos(at), "M5 arena 不支持非 trivial 字段 %s（arena 不调析构）", typeName(f.Type))
			}
		default:
			return unsupported(l.pos(at), "M5 arena 不支持字段类型 %s（arena 不调析构）", typeName(f.Type))
		}
	}
	return nil
}

func (l *gcLower) expr(e ast.Expr, mode gcVarMode) (string, error) {
	switch x := e.(type) {
	case *ast.Ident:
		if x.Name == "_" {
			return "", unsupported(l.pos(x), "空白标识符 _ 不能作为值")
		}
		if x.Name == "nil" {
			return "", unsupported(l.pos(x), "nil（GC PoC 不支持）")
		}
		if obj, ok := l.def.Info.Uses[x].(*types.Var); ok && l.boxed[obj] {
			return "(*" + cppIdent(x.Name) + ")", nil
		}
		return cppIdent(x.Name), nil
	case *ast.BasicLit:
		switch x.Kind {
		case token.INT, token.FLOAT:
			return goNumberLiteral(x.Value), nil
		case token.STRING:
			s, err := cppStringLiteral(x.Value)
			if err != nil {
				return "", unsupported(l.pos(x), "字符串字面量: %v", err)
			}
			return s, nil
		default:
			return "", unsupported(l.pos(x), "字面量 %s（GC PoC 未覆盖）", x.Kind)
		}
	case *ast.ParenExpr:
		inner, err := l.expr(x.X, mode)
		if err != nil {
			return "", err
		}
		return "(" + inner + ")", nil
	case *ast.UnaryExpr:
		return l.unary(x, mode)
	case *ast.BinaryExpr:
		left, err := l.expr(x.X, gcModeValue)
		if err != nil {
			return "", err
		}
		right, err := l.expr(x.Y, gcModeValue)
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("(%s %s %s)", left, x.Op.String(), right), nil
	case *ast.SelectorExpr:
		return l.selector(x)
	case *ast.CompositeLit:
		return l.valueLit(x)
	case *ast.CallExpr:
		return l.call(x)
	case *ast.FuncLit:
		return l.funcLit(x)
	default:
		return "", unsupported(l.pos(e), "表达式 %T（GC PoC 未覆盖）", e)
	}
}

func (l *gcLower) unary(x *ast.UnaryExpr, mode gcVarMode) (string, error) {
	switch x.Op {
	case token.AND:
		named, init, ok, err := l.gcAllocLit(x)
		if err != nil {
			return "", err
		}
		if !ok {
			return "", unsupported(l.pos(x), "取非字面量地址 &%T（GC PoC 只支持 &T{...} / new(T)）", x.X)
		}
		return gcMakeAlloc(mode, named, init), nil
	case token.SUB, token.ADD, token.NOT:
		inner, err := l.expr(x.X, gcModeValue)
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("(%s%s)", x.Op.String(), inner), nil
	case token.MUL:
		inner, err := l.expr(x.X, gcModeValue)
		if err != nil {
			return "", err
		}
		return "(*" + inner + ")", nil
	default:
		return "", unsupported(l.pos(x), "一元运算符 %s（GC PoC 未覆盖）", x.Op)
	}
}

func (l *gcLower) valueLit(cl *ast.CompositeLit) (string, error) {
	named, ok := types.Unalias(l.def.Info.TypeOf(cl)).(*types.Named)
	if !ok {
		return "", unsupported(l.pos(cl), "复合字面量不是本包 struct")
	}
	st := l.structs[named.Obj().Name()]
	if st == nil {
		return "", unsupported(l.pos(cl), "未知 struct %s", named.Obj().Name())
	}
	body, err := l.structBody(cl, st)
	if err != nil {
		return "", err
	}
	return st.Name + "{" + body + "}", nil
}

// structBody 支持位置式与命名式（命名式按 struct 字段顺序重排，缺省补零值）。
// 指针字段的值若是局部 unique_ptr 变量，按 M3 生成 std::move（所有权移入字段）。
func (l *gcLower) structBody(cl *ast.CompositeLit, st *gcStruct) (string, error) {
	if len(cl.Elts) == 0 {
		return "", nil
	}
	if _, ok := cl.Elts[0].(*ast.KeyValueExpr); ok {
		vals := make(map[string]string, len(cl.Elts))
		for _, e := range cl.Elts {
			pair, ok := e.(*ast.KeyValueExpr)
			if !ok {
				return "", unsupported(l.pos(cl), "结构体字面量不能混用命名式与位置式")
			}
			key, ok := pair.Key.(*ast.Ident)
			if !ok {
				return "", unsupported(l.pos(pair), "结构体字面量字段名必须是标识符")
			}
			code, err := l.fieldValue(pair.Value)
			if err != nil {
				return "", err
			}
			vals[key.Name] = code
		}
		parts := make([]string, 0, len(st.Fields))
		for _, f := range st.Fields {
			if v, ok := vals[f.Name]; ok {
				parts = append(parts, v)
				continue
			}
			parts = append(parts, gcZero(f.Type, l.def.ImportPath))
		}
		return strings.Join(parts, ", "), nil
	}
	elems := make([]string, 0, len(cl.Elts))
	for i, e := range cl.Elts {
		if _, isKV := e.(*ast.KeyValueExpr); isKV {
			return "", unsupported(l.pos(cl), "结构体字面量不能混用命名式与位置式")
		}
		code, err := l.allocExpr(e, nil, gcModeValue)
		if err != nil {
			return "", err
		}
		if i < len(st.Fields) && gcIsPtrType(st.Fields[i].Type) {
			code, err = l.maybeMove(e, code)
			if err != nil {
				return "", err
			}
		}
		elems = append(elems, code)
	}
	return strings.Join(elems, ", "), nil
}

func (l *gcLower) fieldValue(e ast.Expr) (string, error) {
	code, err := l.allocExpr(e, nil, gcModeValue)
	if err != nil {
		return "", err
	}
	return l.maybeMove(e, code)
}

// maybeMove：字段值是指针变量且分析判定 M3 -> std::move（unique_ptr 所有权移入）。
func (l *gcLower) maybeMove(e ast.Expr, code string) (string, error) {
	id, ok := e.(*ast.Ident)
	if !ok {
		return code, nil
	}
	obj, ok := l.def.Info.Uses[id].(*types.Var)
	if !ok || !gcIsPtrType(obj.Type()) {
		return code, nil
	}
	if l.ana.movedVars[obj] {
		return "std::move(" + code + ")", nil
	}
	return code, nil
}

func (l *gcLower) call(c *ast.CallExpr) (string, error) {
	if lit, ok := c.Fun.(*ast.FuncLit); ok {
		args, err := l.callArgs(c)
		if err != nil {
			return "", err
		}
		fn, err := l.funcLit(lit)
		if err != nil {
			return "", err
		}
		return "(" + fn + ")(" + args + ")", nil
	}
	id, ok := c.Fun.(*ast.Ident)
	if !ok {
		return "", unsupported(l.pos(c), "调用 %T（GC PoC 只支持同包函数调用）", c.Fun)
	}
	if id.Name == "println" || id.Name == "print" {
		return "", unsupported(l.pos(c), "%s 只能作为语句使用（GC PoC）", id.Name)
	}
	if _, isFunc := l.funcs[id.Name]; isFunc {
		args, err := l.callArgs(c)
		if err != nil {
			return "", err
		}
		return cppIdent(id.Name) + "(" + args + ")", nil
	}
	// 闭包变量调用：next() / add(5)。
	if obj, ok := l.def.Info.Uses[id].(*types.Var); ok {
		if _, isSig := types.Unalias(obj.Type()).(*types.Signature); isSig {
			args, err := l.callArgs(c)
			if err != nil {
				return "", err
			}
			return cppIdent(id.Name) + "(" + args + ")", nil
		}
	}
	return "", unsupported(l.pos(c), "未知函数 %s（GC PoC 只支持包内函数与闭包变量）", id.Name)
}

// callArgs：实参若是 &T{...}/new(T) 且形参是指针 -> M4 共享（跨函数边界）。
func (l *gcLower) callArgs(c *ast.CallExpr) (string, error) {
	args := make([]string, 0, len(c.Args))
	for _, a := range c.Args {
		code, err := l.expr(a, gcModeShared)
		if err != nil {
			return "", err
		}
		args = append(args, code)
	}
	return strings.Join(args, ", "), nil
}

// funcLit 生成 C++ lambda：写捕获 shared（M4），只读捕获值拷贝（0 RC）。
func (l *gcLower) funcLit(x *ast.FuncLit) (string, error) {
	writes := l.ana.writeCaps[x]
	reads := l.ana.readCaps[x]

	var caps []string
	seen := map[string]bool{}
	for v := range writes {
		if !seen[v.Name()] {
			caps = append(caps, cppIdent(v.Name()))
			seen[v.Name()] = true
		}
	}
	for v := range reads {
		if !seen[v.Name()] {
			caps = append(caps, cppIdent(v.Name()))
			seen[v.Name()] = true
		}
	}
	sort.Strings(caps)

	sig, ok := types.Unalias(l.def.Info.TypeOf(x)).(*types.Signature)
	if !ok {
		return "", unsupported(l.pos(x), "无法确定闭包类型")
	}
	var params []string
	for i := 0; i < sig.Params().Len(); i++ {
		pv := sig.Params().At(i)
		pt, err := gcParamType(pv.Type(), l.pos(x), l.def.ImportPath)
		if err != nil {
			return "", err
		}
		params = append(params, pt+" "+cppIdent(pv.Name()))
	}
	ret := "void"
	if sig.Results().Len() == 1 {
		rt, err := gcValueType(sig.Results().At(0).Type(), l.pos(x), l.def.ImportPath)
		if err != nil {
			return "", err
		}
		ret = rt
	}

	// 保存外层上下文，lambda 体内只对写捕获标量做 (*x)。
	oldBoxed, oldB, oldIndent, oldCur := l.boxed, l.b, l.indent, l.curFunc
	// 装箱变量在 lambda 内外都按 (*x) 访问：闭包捕获的是 shared_ptr 拷贝，解引用才共享同一堆变量。
	l.boxed = l.ana.boxedVars
	var tmp strings.Builder
	l.b = &tmp
	l.indent = 1
	err := l.block(x.Body)
	l.b, l.boxed, l.indent, l.curFunc = oldB, oldBoxed, oldIndent, oldCur
	if err != nil {
		return "", err
	}
	body := tmp.String()
	return "[" + strings.Join(caps, ", ") + "](" + strings.Join(params, ", ") + ") -> " + ret + " {\n" + body + "}", nil
}
