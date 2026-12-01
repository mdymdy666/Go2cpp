package main

// gc_model.go 是「GC 所有权模型」PoC 的独立 lowering，**不接 lower.go 主流程**：
// 只有显式传 -gc-model 时才走这里，既有 205 checks 的生成路径完全不受影响。
//
// 模型：跨作用域可达的 *T 一律映射为 std::shared_ptr<T>（引用计数）。
//   - 函数内 p := &T{...}  -> auto p = std::make_shared<T>(T{...});
//   - 传参 *T              -> std::shared_ptr<T>（共享所有权，不拷贝对象）；
//   - 返回 *T              -> std::shared_ptr<T>（逃逸对象由返回的计数持有）；
//   - 结构体字段 *T        -> std::shared_ptr<T>。
//
// 循环引用无法被 RC 回收：PoC 在生成前静态检测 struct 指针字段的环，
// 命中即 <file>:<line>: unsupported 退出，不落盘半成品。
// 方案对比与取舍见 docs/plans/transpiler-gc-ownership-2026-12-01.md。
//
// PoC 支持子集（其余一律 unsupported，不静默生成）：
//   - 单包；struct 类型（字段为基础类型或 *本包struct）；无嵌入字段；
//   - 函数无 receiver / 无泛型 / 无命名返回值；参数与返回值 0 或 1 个；
//   - 语句：:=（单值）、赋值/复合赋值、表达式语句、return、if/else、var；
//   - 表达式：标识符、基本字面量、&T{...}、T{...}、字段访问、同包函数调用、println。

import (
	"fmt"
	"go/ast"
	"go/token"
	"go/types"
	"os"
	"path/filepath"
	"strings"
)

// GCModelSharedPtr 是 PoC 唯一实现的模型名（std::shared_ptr 引用计数）。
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
}

type gcFunc struct {
	Name   string
	At     Pos
	IsMain bool
	Params []gcParam
	Result types.Type
	Body   *ast.BlockStmt
}

// EmitGCModel 把单包里的最小指针场景生成到 outDir/gc_model.cpp。
// 先完成全部校验与内容拼接，成功后才创建目录落盘（与 EmitProject 一致）。
func EmitGCModel(set *ProjectSet, outDir string, opts GCModelOptions) error {
	if opts.Model != GCModelSharedPtr {
		return fmt.Errorf("未知 -gc-model 值 %q（PoC 只实现 %s）", opts.Model, GCModelSharedPtr)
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

	src, err := gcBuildSource(def, structs, byName, funcs, byFunc)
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

// gcCheckCycles 对「struct 指针字段」建图并找环。shared_ptr 的引用计数
// 无法回收环（Go 的 GC 可以），PoC 选择显式拒绝，而不是生成会泄漏的代码。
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
				return unsupported(f.At, "循环引用 %s（shared_ptr 引用计数无法回收环，见 docs/plans/transpiler-gc-ownership-2026-12-01.md）", strings.Join(cycle, " -> "))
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
						gf.Params = append(gf.Params, gcParam{Name: n.Name, At: posOf(def.Fset, def.SrcDir, n.Pos()), Type: pt})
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

// gcCppType 是 GC PoC 的类型映射：*T -> std::shared_ptr<T>。
func gcCppType(t types.Type, at Pos, pkgPath string) (string, error) {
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
		named, ok := types.Unalias(tt.Elem()).(*types.Named)
		if !ok {
			return "", unsupported(at, "指针类型 %s（GC PoC 只支持 *本包struct）", typeName(t))
		}
		if _, ok := named.Underlying().(*types.Struct); !ok {
			return "", unsupported(at, "指针类型 %s（GC PoC 只支持 *本包struct）", typeName(t))
		}
		if obj := named.Obj(); obj.Pkg() == nil || obj.Pkg().Path() != pkgPath {
			return "", unsupported(at, "跨包指针类型 %s（GC PoC 只支持本包 struct）", typeName(t))
		}
		return "std::shared_ptr<" + named.Obj().Name() + ">", nil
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
		return "", unsupported(at, "类型 %s（GC PoC 只支持基础类型与 *struct）", typeName(t))
	}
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

func gcDecl(fn *gcFunc, pkgPath string) (string, error) {
	params := make([]string, 0, len(fn.Params))
	for _, p := range fn.Params {
		t, err := gcCppType(p.Type, p.At, pkgPath)
		if err != nil {
			return "", err
		}
		params = append(params, t+" "+cppIdent(p.Name))
	}
	ret := "void"
	if fn.Result != nil {
		var err error
		ret, err = gcCppType(fn.Result, fn.At, pkgPath)
		if err != nil {
			return "", err
		}
	}
	return fmt.Sprintf("%s %s(%s)", ret, gcFuncName(fn), strings.Join(params, ", ")), nil
}

// gcBuildSource 生成单文件 C++（含 struct/函数/go_main/main 包装）。
func gcBuildSource(def *Project, structs []*gcStruct, byName map[string]*gcStruct, funcs []*gcFunc, byFunc map[string]*gcFunc) (string, error) {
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
	fmt.Fprintf(&b, "// 所有权模型: %s（RC；循环引用在生成期拒绝）\n", GCModelSharedPtr)
	fmt.Fprintf(&b, "#include <cstdint>\n#include <iostream>\n#include <memory>\n#include <string>\n\n")
	fmt.Fprintf(&b, "namespace %s {\n\n", ns)

	for _, st := range structs {
		fmt.Fprintf(&b, "struct %s {\n", st.Name)
		for _, f := range st.Fields {
			ft, err := gcCppType(f.Type, f.At, def.ImportPath)
			if err != nil {
				return "", err
			}
			fmt.Fprintf(&b, "  %s %s;\n", ft, cppIdent(f.Name))
		}
		fmt.Fprintf(&b, "};\n\n")
	}

	// 前置声明：main 可能调用定义在其后的函数。
	for _, fn := range funcs {
		decl, err := gcDecl(fn, def.ImportPath)
		if err != nil {
			return "", err
		}
		fmt.Fprintf(&b, "%s;\n", decl)
	}
	fmt.Fprintf(&b, "\n")

	l := &gcLower{b: &b, def: def, structs: byName, funcs: byFunc}
	for _, fn := range funcs {
		decl, err := gcDecl(fn, def.ImportPath)
		if err != nil {
			return "", err
		}
		fmt.Fprintf(&b, "%s {\n", decl)
		l.indent = 1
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

// gcLower 是 GC PoC 的最小 lowering 状态。
type gcLower struct {
	b       *strings.Builder
	indent  int
	def     *Project
	structs map[string]*gcStruct
	funcs   map[string]*gcFunc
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

func (l *gcLower) assign(s *ast.AssignStmt) error {
	if len(s.Lhs) != 1 || len(s.Rhs) != 1 {
		return unsupported(l.pos(s), "多值赋值（GC PoC 只支持单值）")
	}
	lhs, err := l.lvalue(s.Lhs[0])
	if err != nil {
		return err
	}
	if s.Tok == token.DEFINE {
		id, ok := s.Lhs[0].(*ast.Ident)
		if !ok {
			return unsupported(l.pos(s.Lhs[0]), ":= 左侧必须是新变量")
		}
		if id.Name == "_" {
			return unsupported(l.pos(id), "空白标识符 _（GC PoC 不支持）")
		}
		rhs, err := l.expr(s.Rhs[0])
		if err != nil {
			return err
		}
		l.emitf("auto %s = %s;", cppIdent(id.Name), rhs)
		return nil
	}
	op := s.Tok.String()
	switch s.Tok {
	case token.ASSIGN, token.ADD_ASSIGN, token.SUB_ASSIGN, token.MUL_ASSIGN, token.QUO_ASSIGN:
	default:
		return unsupported(l.pos(s), "赋值运算符 %s（GC PoC 未覆盖）", op)
	}
	rhs, err := l.expr(s.Rhs[0])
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
		return cppIdent(x.Name), nil
	case *ast.SelectorExpr:
		return l.selector(x)
	default:
		return "", unsupported(l.pos(e), "赋值目标 %T（GC PoC 只支持变量与字段）", e)
	}
}

// selector 生成字段访问：指针接收者用 ->，值接收者用 .。
func (l *gcLower) selector(x *ast.SelectorExpr) (string, error) {
	recv, err := l.expr(x.X)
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
		code, err := l.expr(a)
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
		code, err := l.expr(s.Results[0])
		if err != nil {
			return err
		}
		l.emitf("return %s;", code)
		return nil
	default:
		return unsupported(l.pos(s), "多返回值（GC PoC 只支持 0/1 个）")
	}
}

func (l *gcLower) ifStmt(s *ast.IfStmt) error {
	if s.Init != nil {
		l.emitf("{")
		l.indent++
		if err := l.stmt(s.Init); err != nil {
			return err
		}
	}
	cond, err := l.expr(s.Cond)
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
			typ, err := gcCppType(obj.Type(), l.pos(n), l.def.ImportPath)
			if err != nil {
				return err
			}
			if len(vs.Values) > i {
				code, err := l.expr(vs.Values[i])
				if err != nil {
					return err
				}
				l.emitf("%s %s = %s;", typ, cppIdent(n.Name), code)
				continue
			}
			l.emitf("%s %s{};", typ, cppIdent(n.Name))
		}
	}
	return nil
}

func (l *gcLower) expr(e ast.Expr) (string, error) {
	switch x := e.(type) {
	case *ast.Ident:
		if x.Name == "_" {
			return "", unsupported(l.pos(x), "空白标识符 _ 不能作为值")
		}
		if x.Name == "nil" {
			return "", unsupported(l.pos(x), "nil（GC PoC 不支持）")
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
		inner, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		return "(" + inner + ")", nil
	case *ast.UnaryExpr:
		return l.unary(x)
	case *ast.BinaryExpr:
		left, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		right, err := l.expr(x.Y)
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
	default:
		return "", unsupported(l.pos(e), "表达式 %T（GC PoC 未覆盖）", e)
	}
}

func (l *gcLower) unary(x *ast.UnaryExpr) (string, error) {
	switch x.Op {
	case token.AND:
		cl, ok := x.X.(*ast.CompositeLit)
		if !ok {
			return "", unsupported(l.pos(x), "取非字面量地址 &%T（GC PoC 只支持 &T{...} 堆对象；Go 的栈地址可自由复制，shared_ptr 模型无法无损表达）", x.X)
		}
		return l.addrLit(cl, l.def.Info.TypeOf(x))
	case token.SUB, token.ADD, token.NOT:
		inner, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("(%s%s)", x.Op.String(), inner), nil
	case token.MUL:
		return "", unsupported(l.pos(x), "指针解引用 *p（GC PoC 未覆盖；字段访问直接走 p->f）")
	default:
		return "", unsupported(l.pos(x), "一元运算符 %s（GC PoC 未覆盖）", x.Op)
	}
}

// addrLit 把 &T{...} 生成为 std::make_shared<T>(T{...})：所有权从创建点开始由计数管理。
func (l *gcLower) addrLit(cl *ast.CompositeLit, t types.Type) (string, error) {
	ptr, ok := types.Unalias(t).(*types.Pointer)
	if !ok {
		return "", unsupported(l.pos(cl), "&T{...} 的类型不是指针")
	}
	named, ok := types.Unalias(ptr.Elem()).(*types.Named)
	if !ok {
		return "", unsupported(l.pos(cl), "&T{...} 的元素不是本包 struct")
	}
	st := l.structs[named.Obj().Name()]
	if st == nil {
		return "", unsupported(l.pos(cl), "未知 struct %s", named.Obj().Name())
	}
	body, err := l.structBody(cl, st)
	if err != nil {
		return "", err
	}
	return "std::make_shared<" + st.Name + ">(" + st.Name + "{" + body + "})", nil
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
			code, err := l.expr(pair.Value)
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
	for _, e := range cl.Elts {
		if _, isKV := e.(*ast.KeyValueExpr); isKV {
			return "", unsupported(l.pos(cl), "结构体字面量不能混用命名式与位置式")
		}
		code, err := l.expr(e)
		if err != nil {
			return "", err
		}
		elems = append(elems, code)
	}
	return strings.Join(elems, ", "), nil
}

func (l *gcLower) call(c *ast.CallExpr) (string, error) {
	id, ok := c.Fun.(*ast.Ident)
	if !ok {
		return "", unsupported(l.pos(c), "调用 %T（GC PoC 只支持同包函数调用）", c.Fun)
	}
	if id.Name == "println" || id.Name == "print" {
		return "", unsupported(l.pos(c), "%s 只能作为语句使用（GC PoC）", id.Name)
	}
	if _, ok := l.funcs[id.Name]; !ok {
		return "", unsupported(l.pos(c), "未知函数 %s（GC PoC 只支持包内函数）", id.Name)
	}
	args := make([]string, 0, len(c.Args))
	for _, a := range c.Args {
		code, err := l.expr(a)
		if err != nil {
			return "", err
		}
		args = append(args, code)
	}
	return cppIdent(id.Name) + "(" + strings.Join(args, ", ") + ")", nil
}
