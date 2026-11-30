package main

import (
	"fmt"
	"go/token"
	"go/types"
	"strconv"
	"strings"
)

// CppParam 是生成 C++ 函数签名里的一个参数/返回值。
type CppParam struct {
	Name string
	Type string
}

// CppFunc 是一个已 lowering 的 C++ 函数；Body 是带缩进的行。
type CppFunc struct {
	Name       string
	Params     []CppParam
	Results    []CppParam
	ReturnType string
	Body       []string
}

// CppMethod 是降到 C++ 的值接收者方法。
type CppMethod struct {
	RecvType string
	Fn       *CppFunc
}

// CppPackage 是 emit.go 的输入。
type CppPackage struct {
	Name        string
	Namespace   string
	FileBase    string
	ImportPath  string
	SrcDir      string
	Module      string
	Deps        []string
	StdImports  []string
	NeedsStdlib bool
	Structs     []*StructType
	Methods     []*CppMethod
	Funcs       []*CppFunc
	HasMain     bool
	HasGo       bool
}

// LowerPackage 把 Typed IR 转成 C++ 函数体。本轮包含两条 lowering：
//  1. go func(){...}()  ->  detail::go_spawn([捕获]() mutable {...});
//  2. make/close/send/recv/range-over-chan -> go::Chan<T> 的 Make/Close/Send/Recv。
func LowerPackage(pkg *Package, namespaces map[string]string) (*CppPackage, error) {
	cpp := &CppPackage{
		Name:        pkg.Name,
		Namespace:   chooseNamespace(pkg, namespaces),
		FileBase:    pkg.Name,
		ImportPath:  pkg.ImportPath,
		HasMain:     pkg.HasMain,
		HasGo:       pkg.HasGo,
		NeedsStdlib: pkg.NeedsStdlib,
	}
	if cpp.FileBase == "" {
		cpp.FileBase = "go2cpp_pkg"
	}
	if pkg.Name == "main" {
		cpp.FileBase = "main"
	}
	for _, fn := range pkg.Funcs {
		f, err := lowerFunc(pkg, fn, namespaces)
		if err != nil {
			return nil, err
		}
		cpp.Funcs = append(cpp.Funcs, f)
	}
	for _, m := range pkg.Methods {
		l := &lowerer{pkg: pkg, namespaces: namespaces, nonNil: make(map[string]bool), recvName: m.RecvName}
		f, err := lowerFuncWith(pkg, m.Fn, namespaces, l)
		if err != nil {
			return nil, err
		}
		cpp.Methods = append(cpp.Methods, &CppMethod{RecvType: m.RecvType, Fn: f})
	}
	cpp.NeedsStdlib = pkg.NeedsStdlib
	cpp.Structs = pkg.Structs
	return cpp, nil
}

// chooseNamespace 返回包在整组包内统一计算出的 C++ 命名空间；缺失时回退旧规则。
func chooseNamespace(pkg *Package, namespaces map[string]string) string {
	if ns, ok := namespaces[pkg.ImportPath]; ok && ns != "" {
		return ns
	}
	return "g2c_" + sanitizeIdent(pkg.Name)
}

type lowerer struct {
	pkg        *Package
	namespaces map[string]string // importPath -> C++ 命名空间
	nonNil     map[string]bool   // make 直接产生的 chan 变量（静态非 nil，跳过守卫）
	recvName   string            // 值接收者方法里的 receiver 名
	substSlice string            // sort.Slice less 里的切片变量名
	substI     string            // less 的第一个参数名
	substJ     string            // less 的第二个参数名
	lines      []string
	indent     int
	tmp        int
}

func lowerFunc(pkg *Package, fn *Func, namespaces map[string]string) (*CppFunc, error) {
	l := &lowerer{pkg: pkg, namespaces: namespaces, nonNil: make(map[string]bool)}
	return lowerFuncWith(pkg, fn, namespaces, l)
}

func lowerFuncWith(pkg *Package, fn *Func, namespaces map[string]string, l *lowerer) (*CppFunc, error) {
	out := &CppFunc{}
	if fn.IsMain {
		out.Name = "go_main"
	} else {
		out.Name = cppIdent(fn.Name)
	}
	for i, p := range fn.Params {
		name := p.Name
		if name == "" || name == "_" {
			name = fmt.Sprintf("arg%d", i)
		}
		typ, err := cppType(p.Type, p.Pos)
		if err != nil {
			return nil, err
		}
		out.Params = append(out.Params, CppParam{Name: cppIdent(name), Type: typ})
	}
	for i, p := range fn.Results {
		typ, err := cppType(p.Type, p.Pos)
		if err != nil {
			return nil, err
		}
		name := p.Name
		if name == "" {
			name = fmt.Sprintf("res%d", i)
		}
		out.Results = append(out.Results, CppParam{Name: name, Type: typ})
	}
	switch len(out.Results) {
	case 0:
		out.ReturnType = "void"
	case 1:
		out.ReturnType = out.Results[0].Type
	default:
		parts := make([]string, 0, len(out.Results))
		for _, r := range out.Results {
			parts = append(parts, r.Type)
		}
		out.ReturnType = "std::tuple<" + strings.Join(parts, ", ") + ">"
	}
	l.indent++
	if err := l.blockBody(fn.Body); err != nil {
		return nil, err
	}
	l.indent--
	out.Body = l.lines
	return out, nil
}

func (l *lowerer) emit(format string, args ...any) {
	l.lines = append(l.lines, strings.Repeat("  ", l.indent)+fmt.Sprintf(format, args...))
}

func (l *lowerer) newTmp(prefix string) string {
	l.tmp++
	return fmt.Sprintf("%s%d", prefix, l.tmp)
}

func (l *lowerer) block(b *BlockStmt) error {
	l.emit("{")
	l.indent++
	if err := l.blockBody(b); err != nil {
		return err
	}
	l.indent--
	l.emit("}")
	return nil
}

func (l *lowerer) blockBody(b *BlockStmt) error {
	for _, s := range b.Stmts {
		if err := l.stmt(s); err != nil {
			return err
		}
	}
	return nil
}

func (l *lowerer) stmt(s Stmt) error {
	switch st := s.(type) {
	case *BlockStmt:
		return l.block(st)
	case *ExprStmt:
		return l.exprStmt(st)
	case *AssignStmt:
		return l.assign(st)
	case *VarDeclStmt:
		return l.varDecl(st)
	case *IncDecStmt:
		x, err := l.expr(st.X)
		if err != nil {
			return err
		}
		l.emit("%s%s;", x, st.Tok.String())
		return nil
	case *IfStmt:
		return l.ifStmt(st)
	case *ForStmt:
		return l.forStmt(st)
	case *RangeStmt:
		return l.rangeStmt(st)
	case *ReturnStmt:
		return l.returnStmt(st)
	case *GoStmt:
		return l.goStmt(st)
	case *SelectStmt:
		return l.selectStmt(st)
	case *SendStmt:
		ch, err := l.expr(st.Chan)
		if err != nil {
			return err
		}
		v, err := l.expr(st.Value)
		if err != nil {
			return err
		}
		if id, ok := st.Chan.(*Ident); ok && !l.nonNil[id.Name] {
			l.emit("if (!(%s).Valid()) { throw std::runtime_error(\"nil channel: Go 语义为永久阻塞（见 docs/plans/task100-deviations-2026-11-30.md）\"); }", ch)
		}
		l.emit("(%s).Send(%s);", ch, v)
		return nil
	case *BranchStmt:
		switch st.Tok {
		case token.BREAK:
			l.emit("break;")
		case token.CONTINUE:
			l.emit("continue;")
		default:
			return unsupported(st.Pos(), "%s", st.Tok)
		}
		return nil
	case *EmptyStmt:
		return nil
	default:
		return unsupported(s.Pos(), "lowering 未覆盖的语句 %T", s)
	}
}

func (l *lowerer) exprStmt(s *ExprStmt) error {
	if call, ok := s.X.(*CallExpr); ok {
		if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "io" && sel.Sel == "Copy" {
			return l.ioCopy(call)
		}
		if call.Builtin == "delete" {
			m, err := l.expr(call.Args[0])
			if err != nil {
				return err
			}
			k, err := l.expr(call.Args[1])
			if err != nil {
				return err
			}
			l.emit("(%s).erase(%s);", m, k)
			return nil
		}
		if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X != nil {
			if key, ok := stdMethodKey(sel.X.Type(), sel.Sel); ok {
				switch key {
				case "bytes.Buffer.WriteString":
					if len(call.Args) != 1 {
						return unsupported(call.Pos(), "Buffer.WriteString 需要 1 个参数")
					}
					recv, err := l.expr(sel.X)
					if err != nil {
						return err
					}
					v, err := l.expr(call.Args[0])
					if err != nil {
						return err
					}
					l.emit("%s += %s;", recv, v)
					return nil
				case "bytes.Buffer.Reset":
					recv, err := l.expr(sel.X)
					if err != nil {
						return err
					}
					l.emit("%s.clear();", recv)
					return nil
				}
			}
		}
		if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "sort" {
			if sel.Sel == "Slice" {
				return l.sortSlice(call)
			}
			switch sel.Sel {
			case "Ints", "Strings":
				if len(call.Args) != 1 {
					return unsupported(call.Pos(), "sort.%s 需要 1 个参数", sel.Sel)
				}
				arg, err := l.expr(call.Args[0])
				if err != nil {
					return err
				}
				l.emit("std::sort((%s).begin(), (%s).end());", arg, arg)
				return nil
			}
		}
		if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "fmt" {
			if sel.Sel == "Println" || sel.Sel == "Printf" {
				return l.printCallTo(call, sel.Sel)
			}
		}
		// once.Do(func(){...}) -> once.DoNoThrow([&captures]() {...})，贴近 Go 的 panic 语义。
		if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X != nil && len(call.Args) == 1 {
			if key, ok := stdMethodKey(sel.X.Type(), sel.Sel); ok && key == "sync.Once.Do" {
				recv, err := l.expr(sel.X)
				if err != nil {
					return err
				}
				lit, ok := call.Args[0].(*FuncLit)
				if !ok {
					return unsupported(call.Args[0].Pos(), "sync.Once.Do 只支持函数字面量实参")
				}
				refs := make([]string, 0, len(lit.Captures))
				for _, c := range lit.Captures {
					refs = append(refs, "&"+cppIdent(c))
				}
				l.emit("%s.DoNoThrow([%s]() {", recv, strings.Join(refs, ", "))
				l.indent++
				if err := l.blockBody(lit.Body); err != nil {
					return err
				}
				l.indent--
				l.emit("});")
				return nil
			}
		}
		switch call.Builtin {
		case "close":
			ch, err := l.expr(call.Args[0])
			if err != nil {
				return err
			}
			l.emit("(%s).Close();", ch)
			return nil
		case "println", "print":
			return l.printCall(call)
		case "make":
			// make 只会出现在表达式位置；作为语句没有任何效果。
			return unsupported(s.Pos(), "make 作为独立语句")
		}
	}
	if recv, ok := s.X.(*RecvExpr); ok {
		if ctxExpr, ok := l.doneSignalCtx(recv.Chan); ok {
			l.emit("go::WaitDone(%s);", ctxExpr)
			return nil
		}
		ch, err := l.expr(recv.Chan)
		if err != nil {
			return err
		}
		if id, ok := recv.Chan.(*Ident); ok && !l.nonNil[id.Name] {
			l.emit("if (!(%s).Valid()) { throw std::runtime_error(\"nil channel: Go 语义为永久阻塞（见 docs/plans/task100-deviations-2026-11-30.md）\"); }", ch)
		}
		l.emit("(void)(%s).Recv();", ch)
		return nil
	}
	e, err := l.expr(s.X)
	if err != nil {
		return err
	}
	l.emit("%s;", e)
	return nil
}

func (l *lowerer) printCall(call *CallExpr) error {
	parts := []string{"std::cerr", "<< std::boolalpha"}
	for i, arg := range call.Args {
		e, err := l.expr(arg)
		if err != nil {
			return err
		}
		parts = append(parts, "<< "+e)
		if i != len(call.Args)-1 {
			parts = append(parts, "<< ' '")
		}
	}
	if call.Builtin == "println" {
		parts = append(parts, `<< '\n'`)
	}
	l.emit("%s;", strings.Join(parts, " "))
	return nil
}

func (l *lowerer) assign(s *AssignStmt) error {
	// v, ok := x.(T) -> any_cast 指针检测。
	if s.Define && len(s.Lhs) == 2 && len(s.Rhs) == 1 {
		if ta, ok := s.Rhs[0].(*TypeAssertExpr); ok {
			base, err := l.expr(ta.X)
			if err != nil {
				return err
			}
			t, err := cppType(ta.Asserted, ta.Pos())
			if err != nil {
				return err
			}
			tmp := l.newTmp("__any")
			l.emit("auto* %s = std::any_cast<%s>(&%s);", tmp, t, base)
			varName := ""
			if id, ok := s.Lhs[0].(*Ident); ok && id.Name != "_" {
				varName = cppIdent(id.Name)
			}
			okName := ""
			if id, ok := s.Lhs[1].(*Ident); ok && id.Name != "_" {
				okName = cppIdent(id.Name)
			}
			if okName != "" {
				l.emit("bool %s = %s != nullptr;", okName, tmp)
			}
			if varName != "" {
				l.emit("%s %s = %s != nullptr ? *%s : %s{};", t, varName, tmp, tmp, t)
			}
			return nil
		}
	}
	// data, _ := io.ReadAll(r) -> std::string data = <内容>;
	if s.Define && len(s.Lhs) == 2 && len(s.Rhs) == 1 {
		if call, ok := s.Rhs[0].(*CallExpr); ok {
			if sel, ok := call.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "io" && sel.Sel == "ReadAll" {
				expr, err := l.expr(call)
				if err != nil {
					return err
				}
				if id, ok := s.Lhs[0].(*Ident); ok && id.Name != "_" {
					l.emit("std::string %s = %s;", cppIdent(id.Name), expr)
				}
				return nil
			}
		}
	}
	// v, ok := m[k] / _, ok := m[k] -> find() 语义（Go 读不存在的键不插入）。
	if s.Define && len(s.Lhs) == 2 && len(s.Rhs) == 1 {
		if idx, ok := s.Rhs[0].(*IndexExpr); ok {
			if _, isMap := types.Unalias(idx.X.Type()).(*types.Map); isMap {
				base, err := l.expr(idx.X)
				if err != nil {
					return err
				}
				key, err := l.expr(idx.Index)
				if err != nil {
					return err
				}
				tmp := l.newTmp("__map")
				l.emit("auto %s = (%s).find(%s);", tmp, base, key)
				varName := ""
				if id, ok := s.Lhs[0].(*Ident); ok && id.Name != "_" {
					varName = cppIdent(id.Name)
				}
				okName := ""
				if id, ok := s.Lhs[1].(*Ident); ok && id.Name != "_" {
					okName = cppIdent(id.Name)
				}
				if okName != "" {
					l.emit("bool %s = %s != (%s).end();", okName, tmp, base)
				}
				if varName != "" {
					mapType := types.Unalias(idx.X.Type()).(*types.Map)
					valT, err := cppType(mapType.Elem(), idx.Pos())
					if err != nil {
						return err
					}
					l.emit("%s %s = %s != (%s).end() ? %s->second : %s{};", valT, varName, tmp, base, tmp, valT)
				}
				return nil
			}
		}
	}
	// s = append(s, x) -> s.push_back(x)（P3 只支持同一切片变量）。
	if len(s.Lhs) == 1 && len(s.Rhs) == 1 {
		if call, ok := s.Rhs[0].(*CallExpr); ok && call.Builtin == "append" && len(call.Args) == 2 {
			lhs, ok := s.Lhs[0].(*Ident)
			if !ok {
				return unsupported(s.Pos(), "append 赋值左侧必须是标识符")
			}
			recv, err := l.expr(call.Args[0])
			if err != nil {
				return err
			}
			if recv != cppIdent(lhs.Name) {
				return unsupported(s.Pos(), "append 只支持 s = append(s, x)")
			}
			v, err := l.expr(call.Args[1])
			if err != nil {
				return err
			}
			l.emit("%s.push_back(%s);", recv, v)
			return nil
		}
	}
	// make 直接产生的 chan 静态非 nil，后续 send/recv 跳过 nil 守卫。
	if len(s.Lhs) == 1 && len(s.Rhs) == 1 {
		if call, ok := s.Rhs[0].(*CallExpr); ok && call.Builtin == "make" {
			if id, ok := s.Lhs[0].(*Ident); ok && id.Name != "_" {
				l.nonNil[id.Name] = true
			}
		}
	}
	// ctx, cancel := context.WithCancel(...)：多返回值 -> C++ 结构化绑定。
	if s.Define && len(s.Lhs) >= 2 && len(s.Rhs) == 1 {
		if _, isRecv := s.Rhs[0].(*RecvExpr); !isRecv {
			if tuple, ok := s.Rhs[0].Type().(*types.Tuple); ok && tuple.Len() == len(s.Lhs) {
				expr, err := l.expr(s.Rhs[0])
				if err != nil {
					return err
				}
				names := make([]string, 0, len(s.Lhs))
				for _, lhs := range s.Lhs {
					id, ok := lhs.(*Ident)
					if !ok || id.Name == "_" {
						return unsupported(lhs.Pos(), "多返回值赋值左侧必须是具名标识符")
					}
					names = append(names, cppIdent(id.Name))
				}
				l.emit("auto [%s] = %s;", strings.Join(names, ", "), expr)
				return nil
			}
		}
	}
	// v, ok := <-ch / v := <-ch 走单独路径，保证只 Recv 一次。
	if len(s.Rhs) == 1 {
		if recv, ok := s.Rhs[0].(*RecvExpr); ok {
			ch, err := l.expr(recv.Chan)
			if err != nil {
				return err
			}
			if id, ok := recv.Chan.(*Ident); ok && !l.nonNil[id.Name] {
				l.emit("if (!(%s).Valid()) { throw std::runtime_error(\"nil channel: Go 语义为永久阻塞（见 docs/plans/task100-deviations-2026-11-30.md）\"); }", ch)
			}
			tmp := l.newTmp("__recv")
			l.emit("auto %s = (%s).Recv();", tmp, ch)
			for i, lhs := range s.Lhs {
				id, ok := lhs.(*Ident)
				if !ok {
					return unsupported(lhs.Pos(), "接收赋值左侧不是标识符")
				}
				if id.Name == "_" {
					continue
				}
				field := "first"
				if i == 1 {
					field = "second"
				}
				if s.Define {
					typ, err := cppType(lhs.Type(), lhs.Pos())
					if err != nil {
						return err
					}
					l.emit("%s %s = %s.%s;", typ, cppIdent(id.Name), tmp, field)
				} else {
					l.emit("%s = %s.%s;", cppIdent(id.Name), tmp, field)
				}
			}
			return nil
		}
	}

	if len(s.Lhs) == 1 && isBlank(s.Lhs[0]) && len(s.Rhs) == 1 {
		e, err := l.expr(s.Rhs[0])
		if err != nil {
			return err
		}
		l.emit("(void)(%s);", e)
		return nil
	}

	// 多返回值：auto [a, b] = f();
	if len(s.Rhs) == 1 && len(s.Lhs) > 1 {
		if !s.Define {
			return unsupported(s.Pos(), "多返回值赋值给已有变量（P1 未实现）")
		}
		rhs, err := l.expr(s.Rhs[0])
		if err != nil {
			return err
		}
		names := make([]string, 0, len(s.Lhs))
		for _, lhs := range s.Lhs {
			id, ok := lhs.(*Ident)
			if !ok {
				return unsupported(lhs.Pos(), "多返回值左侧不是标识符")
			}
			names = append(names, cppIdent(id.Name))
		}
		l.emit("auto [%s] = %s;", strings.Join(names, ", "), rhs)
		return nil
	}

	if len(s.Lhs) != len(s.Rhs) {
		return unsupported(s.Pos(), "赋值两侧数量不匹配")
	}

	if s.Define {
		for i := range s.Lhs {
			id, ok := s.Lhs[i].(*Ident)
			if !ok {
				return unsupported(s.Lhs[i].Pos(), ":= 左侧不是标识符")
			}
			rhs, err := l.expr(s.Rhs[i])
			if err != nil {
				return err
			}
			if id.Name == "_" {
				l.emit("(void)(%s);", rhs)
				continue
			}
			typ, err := cppType(s.Lhs[i].Type(), s.Lhs[i].Pos())
			if err != nil {
				return err
			}
			l.emit("%s %s = %s;", typ, cppIdent(id.Name), rhs)
		}
		return nil
	}

	if len(s.Lhs) == 1 {
		lhs, err := l.expr(s.Lhs[0])
		if err != nil {
			return err
		}
		rhs, err := l.expr(s.Rhs[0])
		if err != nil {
			return err
		}
		l.emit("%s %s %s;", lhs, s.Tok.String(), rhs)
		return nil
	}

	lhsParts := make([]string, 0, len(s.Lhs))
	for _, e := range s.Lhs {
		x, err := l.expr(e)
		if err != nil {
			return err
		}
		lhsParts = append(lhsParts, x)
	}
	rhsParts := make([]string, 0, len(s.Rhs))
	for _, e := range s.Rhs {
		x, err := l.expr(e)
		if err != nil {
			return err
		}
		rhsParts = append(rhsParts, x)
	}
	l.emit("std::tie(%s) = std::make_tuple(%s);", strings.Join(lhsParts, ", "), strings.Join(rhsParts, ", "))
	return nil
}

func (l *lowerer) varDecl(s *VarDeclStmt) error {
	if len(s.Values) == 1 && len(s.Names) == 1 {
		if call, ok := s.Values[0].(*CallExpr); ok && call.Builtin == "make" {
			l.nonNil[s.Names[0]] = true
		}
	}
	if len(s.Values) == 0 {
		for i, name := range s.Names {
			if name == "_" {
				continue
			}
			typ, err := cppType(s.Types[i], s.Pos())
			if err != nil {
				return err
			}
			l.emit("%s %s{};", typ, cppIdent(name))
		}
		return nil
	}
	if len(s.Values) == 1 && len(s.Names) > 1 {
		rhs, err := l.expr(s.Values[0])
		if err != nil {
			return err
		}
		names := make([]string, 0, len(s.Names))
		for _, n := range s.Names {
			names = append(names, cppIdent(n))
		}
		l.emit("auto [%s] = %s;", strings.Join(names, ", "), rhs)
		return nil
	}
	if len(s.Values) != len(s.Names) {
		return unsupported(s.Pos(), "var 声明名值数量不匹配")
	}
	for i, name := range s.Names {
		rhs, err := l.expr(s.Values[i])
		if err != nil {
			return err
		}
		if name == "_" {
			l.emit("(void)(%s);", rhs)
			continue
		}
		if s.Types[i] != nil {
			typ, err := cppType(s.Types[i], s.Pos())
			if err != nil {
				return err
			}
			if typ == "std::any" {
				if vt, verr := cppType(s.Values[i].Type(), s.Pos()); verr == nil && vt != "std::any" {
					l.emit("std::any %s = %s{%s};", cppIdent(name), vt, rhs)
					continue
				}
			}
			l.emit("%s %s = %s;", typ, cppIdent(name), rhs)
		} else {
			l.emit("auto %s = %s;", cppIdent(name), rhs)
		}
	}
	return nil
}

func (l *lowerer) ifStmt(s *IfStmt) error {
	if s.Init != nil {
		l.emit("{")
		l.indent++
		if err := l.stmt(s.Init); err != nil {
			return err
		}
	}
	cond, err := l.expr(s.Cond)
	if err != nil {
		return err
	}
	l.emit("if (%s) {", cond)
	l.indent++
	if err := l.blockBody(s.Body); err != nil {
		return err
	}
	l.indent--
	if s.Else != nil {
		l.emit("} else {")
		l.indent++
		if err := l.stmt(s.Else); err != nil {
			return err
		}
		l.indent--
		l.emit("}")
	} else {
		l.emit("}")
	}
	if s.Init != nil {
		l.indent--
		l.emit("}")
	}
	return nil
}

func (l *lowerer) forStmt(s *ForStmt) error {
	if s.Init == nil && s.Post == nil && s.Cond == nil {
		l.emit("for (;;) {")
		l.indent++
		if err := l.blockBody(s.Body); err != nil {
			return err
		}
		l.indent--
		l.emit("}")
		return nil
	}
	l.emit("{")
	l.indent++
	if s.Init != nil {
		if err := l.stmt(s.Init); err != nil {
			return err
		}
	}
	if s.Cond != nil {
		cond, err := l.expr(s.Cond)
		if err != nil {
			return err
		}
		l.emit("while (%s) {", cond)
	} else {
		l.emit("for (;;) {")
	}
	l.indent++
	if err := l.blockBody(s.Body); err != nil {
		return err
	}
	if s.Post != nil {
		if err := l.stmt(s.Post); err != nil {
			return err
		}
	}
	l.indent--
	l.emit("}")
	l.indent--
	l.emit("}")
	return nil
}

func (l *lowerer) rangeStmt(s *RangeStmt) error {
	if s.IsMap {
		x, err := l.expr(s.X)
		if err != nil {
			return err
		}
		keyName, valName := "", ""
		if s.Key != nil && s.Key.Name != "_" {
			keyName = cppIdent(s.Key.Name)
		}
		if s.Value != nil && s.Value.Name != "_" {
			valName = cppIdent(s.Value.Name)
		}
		if keyName == "" || valName == "" {
			return unsupported(s.Pos(), "map range 只支持 for k, v := range m")
		}
		l.emit("for (const auto& [%s, %s] : %s) {", keyName, valName, x)
		l.indent++
		if err := l.blockBody(s.Body); err != nil {
			return err
		}
		l.indent--
		l.emit("}")
		return nil
	}
	if s.IsSlice {
		x, err := l.expr(s.X)
		if err != nil {
			return err
		}
		valName := ""
		if s.Value != nil && s.Value.Name != "_" {
			valName = cppIdent(s.Value.Name)
		}
		keyName := ""
		if s.Key != nil && s.Key.Name != "_" {
			keyName = cppIdent(s.Key.Name)
		}
		switch {
		case valName != "" && keyName == "":
			l.emit("for (const auto& %s : %s) {", valName, x)
		case keyName != "" && valName == "":
			l.emit("for (std::size_t %s = 0; %s < (%s).size(); ++%s) {", keyName, keyName, x, keyName)
		default:
			return unsupported(s.Pos(), "slice range 只支持 for _, v := range s 或 for i := range s")
		}
		l.indent++
		if err := l.blockBody(s.Body); err != nil {
			return err
		}
		l.indent--
		l.emit("}")
		return nil
	}
	ch, err := l.expr(s.X)
	if err != nil {
		return err
	}
	tmp := l.newTmp("__recv")
	l.emit("for (;;) {")
	l.indent++
	l.emit("auto %s = (%s).Recv();", tmp, ch)
	l.emit("if (!%s.second) { break; }", tmp)
	if s.Key != nil && s.Key.Name != "_" {
		if s.Tok == token.DEFINE {
			typ, err := cppType(s.Key.Type(), s.Key.Pos())
			if err != nil {
				return err
			}
			l.emit("%s %s = %s.first;", typ, cppIdent(s.Key.Name), tmp)
		} else {
			l.emit("%s = %s.first;", cppIdent(s.Key.Name), tmp)
		}
	}
	if s.Value != nil && s.Value.Name != "_" {
		if s.Tok == token.DEFINE {
			l.emit("bool %s = %s.second;", cppIdent(s.Value.Name), tmp)
		} else {
			l.emit("%s = %s.second;", cppIdent(s.Value.Name), tmp)
		}
	}
	if err := l.blockBody(s.Body); err != nil {
		return err
	}
	l.indent--
	l.emit("}")
	return nil
}

func (l *lowerer) returnStmt(s *ReturnStmt) error {
	if len(s.Results) == 0 {
		l.emit("return;")
		return nil
	}
	parts := make([]string, 0, len(s.Results))
	for _, r := range s.Results {
		x, err := l.expr(r)
		if err != nil {
			return err
		}
		parts = append(parts, x)
	}
	if len(parts) == 1 {
		l.emit("return %s;", parts[0])
	} else {
		l.emit("return {%s};", strings.Join(parts, ", "))
	}
	return nil
}

func (l *lowerer) goStmt(s *GoStmt) error {
	lit := s.Lit
	if len(lit.Params) != 0 {
		return unsupported(s.Pos(), "go 语句的 func 字面量不能带参数")
	}
	if len(lit.Params) != 0 {
		return unsupported(s.Pos(), "go 语句的 func 字面量不能带参数")
	}
	caps := make([]string, 0, len(lit.Captures))
	for _, c := range lit.Captures {
		caps = append(caps, cppIdent(c))
	}
	refs := make([]string, 0, len(caps))
	for _, c := range caps {
		refs = append(refs, "&"+c)
	}
	l.emit("detail::go_spawn([%s]() mutable {", strings.Join(refs, ", "))
	l.indent++
	if err := l.blockBody(lit.Body); err != nil {
		return err
	}
	l.indent--
	l.emit("});")
	return nil
}

// doneSignalCtx 识别 `ctx.Done()`，返回 ctx 表达式；用于 `<-ctx.Done()` 与 select。
func (l *lowerer) doneSignalCtx(e Expr) (string, bool) {
	call, ok := e.(*CallExpr)
	if !ok {
		return "", false
	}
	sel, ok := call.Fun.(*SelectorExpr)
	if !ok || sel.X == nil {
		return "", false
	}
	key, ok := stdMethodKey(sel.X.Type(), sel.Sel)
	if !ok || key != "context.Context.Done" {
		return "", false
	}
	ctxExpr, err := l.expr(sel.X)
	if err != nil {
		return "", false
	}
	return ctxExpr, true
}

// selectWithNilChan 处理「可能为 nil 的 chan 分支」：Go 中该分支永不就绪，
// 而 go::Chan 默认为 nil 时 RecvCase 会立即命中（语义差异见 deviations），
// 因此生成 `if (ch.Valid()) { select(...) } else { default }` 在运行时排除该分支。
// 只支持「1 个非 default 分支 + default」的最简形态；其它形态显式拒绝。
func (l *lowerer) selectWithNilChan(s *SelectStmt) (bool, error) {
	var nilClause, defaultClause *SelectClause
	nonDefault := 0
	for _, c := range s.Clauses {
		if c.Default {
			defaultClause = c
			continue
		}
		nonDefault++
		if id, ok := c.Chan.(*Ident); ok && !l.nonNil[id.Name] {
			nilClause = c
		}
	}
	if nilClause == nil {
		return false, nil
	}
	if nonDefault != 1 || defaultClause == nil {
		return true, unsupported(s.Pos(), "含可能 nil channel 的 select 只支持「1 个分支 + default」形态")
	}
	if len(nilClause.Lhs) > 0 {
		return true, unsupported(s.Pos(), "nil channel select 分支不支持接收绑定")
	}
	ch, err := l.expr(nilClause.Chan)
	if err != nil {
		return true, err
	}
	sel := l.newTmp("__sel")
	l.emit("if ((%s).Valid()) {", ch)
	l.indent++
	l.emit("auto %s = go::Select({(%s).RecvCase(), go::DefaultCase()});", sel, ch)
	l.emit("switch (%s.index) {", sel)
	l.indent++
	l.emit("case 0: {")
	l.indent++
	if err := l.blockBody(nilClause.Body); err != nil {
		return true, err
	}
	l.emit("break;")
	l.indent--
	l.emit("}")
	l.emit("default: {")
	l.indent++
	if err := l.blockBody(defaultClause.Body); err != nil {
		return true, err
	}
	l.emit("break;")
	l.indent--
	l.emit("}")
	l.indent--
	l.emit("}")
	l.indent--
	l.emit("} else {")
	l.indent++
	if err := l.blockBody(defaultClause.Body); err != nil {
		return true, err
	}
	l.indent--
	l.emit("}")
	return true, nil
}

// selectStmt 把 select 通信子句 lowering 成：
//
//	auto __selN = go::Select({(...).SendCase(v), (...).RecvCase(), go::DefaultCase()});
//	switch (__selN.index) { case 0: {...} ... default: {...} }
//
// 接收绑定从 SelectResult 取值：`v` 用 Value<T>().value_or(T{})（关闭的通道等价零值），
// `ok` 用 .ok（与 Go 的 comma-ok 一致）。
// ioCopy 生成 (dst) += (src)；只支持 dst 为 *bytes.Buffer / bytes.Buffer，src 为
// strings.NewReader / bytes.Buffer。
func (l *lowerer) ioCopy(call *CallExpr) error {
	if len(call.Args) != 2 {
		return unsupported(call.Pos(), "io.Copy 需要 2 个参数")
	}
	dst := call.Args[0]
	if ref, ok := dst.(*RefExpr); ok {
		dst = ref.X
	}
	dstExpr, err := l.expr(dst)
	if err != nil {
		return err
	}
	srcExpr, err := l.expr(call.Args[1])
	if err != nil {
		return err
	}
	l.emit("(%s) += (%s);", dstExpr, srcExpr)
	return nil
}

// sortSlice 生成 std::sort(begin, end, [](a,b){ less })；less 内的 items[i]/items[j]
// 被替换为 lambda 参数 a/b。
func (l *lowerer) sortSlice(call *CallExpr) error {
	if len(call.Args) != 2 {
		return unsupported(call.Pos(), "sort.Slice 需要 2 个参数")
	}
	id, ok := call.Args[0].(*Ident)
	if !ok {
		return unsupported(call.Pos(), "sort.Slice 的第一个参数必须是切片变量")
	}
	lit, ok := call.Args[1].(*FuncLit)
	if !ok || len(lit.Params) != 2 {
		return unsupported(call.Pos(), "sort.Slice 的 less 必须是 func(i, j int) bool")
	}
	if len(lit.Body.Stmts) != 1 {
		return unsupported(call.Pos(), "sort.Slice 的 less 只支持单条 return")
	}
	ret, ok := lit.Body.Stmts[0].(*ReturnStmt)
	if !ok || len(ret.Results) != 1 {
		return unsupported(call.Pos(), "sort.Slice 的 less 只支持单条 return")
	}
	sub := &lowerer{pkg: l.pkg, namespaces: l.namespaces, nonNil: l.nonNil,
		substSlice: id.Name, substI: lit.Params[0], substJ: lit.Params[1]}
	expr, err := sub.expr(ret.Results[0])
	if err != nil {
		return err
	}
	base := cppIdent(id.Name)
	l.emit("std::sort((%s).begin(), (%s).end(), [](const auto& a, const auto& b) { return %s; });", base, base, expr)
	return nil
}

func (l *lowerer) selectStmt(s *SelectStmt) error {
	if handled, err := l.selectWithNilChan(s); handled {
		return err
	}
	if len(s.Clauses) == 0 {
		return unsupported(s.Pos(), "空 select（永久阻塞，P1 未实现）")
	}
	cases := make([]string, 0, len(s.Clauses))
	for _, c := range s.Clauses {
		if c.Default {
			cases = append(cases, "go::DefaultCase()")
			continue
		}
		if ctxExpr, ok := l.doneSignalCtx(c.Chan); ok {
			cases = append(cases, fmt.Sprintf("go::DoneCase(%s)", ctxExpr))
			continue
		}
		ch, err := l.expr(c.Chan)
		if err != nil {
			return err
		}
		if c.IsSend {
			v, err := l.expr(c.Value)
			if err != nil {
				return err
			}
			cases = append(cases, fmt.Sprintf("(%s).SendCase(%s)", ch, v))
			continue
		}
		cases = append(cases, fmt.Sprintf("(%s).RecvCase()", ch))
	}
	sel := l.newTmp("__sel")
	l.emit("auto %s = go::Select({%s});", sel, strings.Join(cases, ", "))
	l.emit("switch (%s.index) {", sel)
	l.indent++
	for i, c := range s.Clauses {
		if c.Default {
			l.emit("default: {")
		} else {
			l.emit("case %d: {", i)
		}
		l.indent++
		if !c.Default && !c.IsSend {
			if err := l.selectRecvBindings(sel, c); err != nil {
				return err
			}
		}
		if err := l.blockBody(c.Body); err != nil {
			return err
		}
		l.emit("break;")
		l.indent--
		l.emit("}")
	}
	l.indent--
	l.emit("}")
	return nil
}

// selectRecvBindings 生成 `v := <-ch` / `v, ok := <-ch` 在 select 分支里的绑定。
// 值走 Value<T>().value_or(T{})：通道已关闭时 Go 给零值，value_or 语义一致；
// 已存在的变量用赋值形式（Go 允许 case 里赋值给外层变量）。
func (l *lowerer) selectRecvBindings(sel string, c *SelectClause) error {
	if len(c.Lhs) == 0 {
		return nil
	}
	ch, ok := types.Unalias(c.Chan.Type()).(*types.Chan)
	if !ok {
		return unsupported(c.At, "select 接收的通道类型 %s", typeName(c.Chan.Type()))
	}
	elem, err := cppType(ch.Elem(), c.At)
	if err != nil {
		return err
	}
	if id := c.Lhs[0]; id.Name != "_" {
		value := fmt.Sprintf("%s.Value<%s>().value_or(%s{})", sel, elem, elem)
		if id.Obj != nil {
			l.emit("%s %s = %s;", elem, cppIdent(id.Name), value)
		} else {
			l.emit("%s = %s;", cppIdent(id.Name), value)
		}
	}
	if len(c.Lhs) == 2 {
		id := c.Lhs[1]
		if id.Name != "_" {
			if id.Obj != nil {
				l.emit("bool %s = %s.ok;", cppIdent(id.Name), sel)
			} else {
				l.emit("%s = %s.ok;", cppIdent(id.Name), sel)
			}
		}
	}
	return nil
}

func (l *lowerer) expr(e Expr) (string, error) {
	switch x := e.(type) {
	case *Ident:
		if x.Name == "_" {
			return "", unsupported(x.Pos(), "空白标识符 _ 不能作为值")
		}
		if l.recvName != "" && x.Name == l.recvName {
			return "(*this)", nil
		}
		return cppIdent(x.Name), nil
	case *MapLit:
		mt, ok := types.Unalias(x.Type()).(*types.Map)
		if !ok {
			return "", unsupported(x.Pos(), "map 字面量类型异常")
		}
		keyT, err := cppType(mt.Key(), x.Pos())
		if err != nil {
			return "", err
		}
		valT, err := cppType(mt.Elem(), x.Pos())
		if err != nil {
			return "", err
		}
		parts := make([]string, 0, len(x.Keys))
		for i := range x.Keys {
			k, err := l.expr(x.Keys[i])
			if err != nil {
				return "", err
			}
			v, err := l.expr(x.Vals[i])
			if err != nil {
				return "", err
			}
			parts = append(parts, "{"+k+", "+v+"}")
		}
		return "std::unordered_map<" + keyT + ", " + valT + ">{" + strings.Join(parts, ", ") + "}", nil
	case *TypeAssertExpr:
		base, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		t, err := cppType(x.Asserted, x.Pos())
		if err != nil {
			return "", err
		}
		return "std::any_cast<" + t + ">(" + base + ")", nil
	case *RefExpr:
		inner, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		return "(" + inner + ")", nil
	case *StructLit:
		parts := make([]string, 0, len(x.Elems))
		for _, e := range x.Elems {
			s, err := l.expr(e)
			if err != nil {
				return "", err
			}
			parts = append(parts, s)
		}
		return x.TypeName + "{" + strings.Join(parts, ", ") + "}", nil
	case *FieldExpr:
		recv, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		return "(" + recv + ")." + cppIdent(x.Sel), nil
	case *SliceLit:
		sl, ok := types.Unalias(x.Type()).(*types.Slice)
		if !ok {
			return "", unsupported(x.Pos(), "切片字面量类型异常")
		}
		elem, err := cppType(sl.Elem(), x.Pos())
		if err != nil {
			return "", err
		}
		parts := make([]string, 0, len(x.Elems))
		for _, e := range x.Elems {
			s, err := l.expr(e)
			if err != nil {
				return "", err
			}
			parts = append(parts, s)
		}
		return "std::vector<" + elem + ">{" + strings.Join(parts, ", ") + "}", nil
	case *IndexExpr:
		if l.substSlice != "" {
			if id, ok := x.X.(*Ident); ok && id.Name == l.substSlice {
				if idx, ok := x.Index.(*Ident); ok {
					if idx.Name == l.substI {
						return "a", nil
					}
					if idx.Name == l.substJ {
						return "b", nil
					}
				}
			}
		}
		base, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		idx, err := l.expr(x.Index)
		if err != nil {
			return "", err
		}
		return "(" + base + ")[" + idx + "]", nil
	case *SliceExpr:
		base, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		sl, ok := types.Unalias(x.X.Type()).(*types.Slice)
		if !ok {
			return "", unsupported(x.Pos(), "切片表达式只支持 []T")
		}
		elem, err := cppType(sl.Elem(), x.Pos())
		if err != nil {
			return "", err
		}
		low := "0"
		high := "((" + base + ").size())"
		if x.Low != nil {
			low, err = l.expr(x.Low)
			if err != nil {
				return "", err
			}
		}
		if x.High != nil {
			high, err = l.expr(x.High)
			if err != nil {
				return "", err
			}
		}
		return "std::vector<" + elem + ">((" + base + ").begin() + " + low + ", (" + base + ").begin() + " + high + ")", nil
	case *SelectorExpr:
		if x.X != nil {
			recv, err := l.expr(x.X)
			if err != nil {
				return "", err
			}
			if named, ok := types.Unalias(x.X.Type()).(*types.Named); ok {
				if obj := named.Obj(); obj.Pkg() != nil && obj.Pkg().Path() == l.pkg.ImportPath {
					return "(" + recv + ")." + cppIdent(x.Sel), nil
				}
			}
			key, ok := stdMethodKey(x.X.Type(), x.Sel)
			if !ok {
				return "", unsupported(x.Pos(), "方法 %s（P4 只支持用户 struct 值与已登记标准库方法）", x.Sel)
			}
			switch key {
			case "context.Context.Done":
				return "go::Done(" + recv + ")", nil
			case "context.Context.Err":
				return "go::Err(" + recv + ")", nil
			}
			return recv + "." + stdMethodMap[key], nil
		}
		if cpp, ok := stdFuncMap[stdKey(x.PkgPath, x.Sel)]; ok {
			return cpp, nil
		}
		if cpp, ok := stdConstMap[stdKey(x.PkgPath, x.Sel)]; ok {
			return cpp, nil
		}
		if ns, ok := l.namespaces[x.PkgPath]; ok {
			return ns + "::" + cppIdent(x.Sel), nil
		}
		return "", unsupported(x.Pos(), "包级引用 %s.%s（Phase C 未登记）", x.PkgPath, x.Sel)
	case *BasicLit:
		switch x.Kind {
		case token.INT, token.FLOAT:
			return goNumberLiteral(x.Value), nil
		case token.STRING:
			s, err := cppStringLiteral(x.Value)
			if err != nil {
				return "", unsupported(x.Pos(), "字符串字面量: %v", err)
			}
			return s, nil
		case token.CHAR:
			return x.Value, nil
		default:
			return "", unsupported(x.Pos(), "字面量类型 %s", x.Kind)
		}
	case *BinaryExpr:
		left, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		right, err := l.expr(x.Y)
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("(%s %s %s)", left, x.Op.String(), right), nil
	case *UnaryExpr:
		inner, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		op := x.Op.String()
		if x.Op == token.XOR {
			op = "~"
		}
		return fmt.Sprintf("(%s%s)", op, inner), nil
	case *ParenExpr:
		inner, err := l.expr(x.X)
		if err != nil {
			return "", err
		}
		return "(" + inner + ")", nil
	case *RecvExpr:
		ch, err := l.expr(x.Chan)
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("(%s).Recv().first", ch), nil
	case *CallExpr:
		return l.call(x)
	default:
		return "", unsupported(e.Pos(), "lowering 未覆盖的表达式 %T", e)
	}
}

func (l *lowerer) call(c *CallExpr) (string, error) {
	// P2：fmt/strings/strconv/errors 的已登记函数直接生成等价 C++ 表达式。
	if sel, ok := c.Fun.(*SelectorExpr); ok && sel.X != nil {
		if key, ok := stdMethodKey(sel.X.Type(), sel.Sel); ok && key == "bytes.Buffer.String" {
			recv, err := l.expr(sel.X)
			if err != nil {
				return "", err
			}
			return recv, nil
		}
	}
	if sel, ok := c.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "io" && sel.Sel == "ReadAll" {
		if len(c.Args) != 1 {
			return "", unsupported(c.Pos(), "io.ReadAll 需要 1 个参数")
		}
		if inner, ok := c.Args[0].(*CallExpr); ok {
			if s2, ok := inner.Fun.(*SelectorExpr); ok && s2.X == nil && s2.PkgPath == "strings" && s2.Sel == "NewReader" && len(inner.Args) == 1 {
				return l.expr(inner.Args[0])
			}
		}
		return l.expr(c.Args[0])
	}
	if sel, ok := c.Fun.(*SelectorExpr); ok && sel.X == nil && sel.PkgPath == "strings" && sel.Sel == "NewReader" {
		if len(c.Args) != 1 {
			return "", unsupported(c.Pos(), "strings.NewReader 需要 1 个参数")
		}
		return l.expr(c.Args[0])
	}
	if sel, ok := c.Fun.(*SelectorExpr); ok && sel.X == nil {
		if expr, handled, err := l.stdlibCall(sel.PkgPath, sel.Sel, c); handled {
			return expr, err
		}
	}
	// ctx.Done()/ctx.Err() 映射为 go::Done(ctx)/go::Err(ctx)，不能再拼一层调用括号。
	if sel, ok := c.Fun.(*SelectorExpr); ok && sel.X != nil {
		if key, ok := stdMethodKey(sel.X.Type(), sel.Sel); ok {
			recv, err := l.expr(sel.X)
			if err != nil {
				return "", err
			}
			switch key {
			case "context.Context.Done":
				return "go::Done(" + recv + ")", nil
			case "context.Context.Err":
				return "go::Err(" + recv + ")", nil
			}
		}
	}
	switch c.Builtin {
	case "make":
		if c.SliceType != nil {
			elem, err := cppType(c.SliceType.Elem(), c.Pos())
			if err != nil {
				return "", err
			}
			n, err := l.expr(c.Args[0])
			if err != nil {
				return "", err
			}
			return "std::vector<" + elem + ">(static_cast<std::size_t>(" + n + "))", nil
		}
		elem, err := cppType(c.ChanType.Elem(), c.Pos())
		if err != nil {
			return "", err
		}
		capacity := "0"
		if len(c.Args) == 1 {
			capacity, err = l.expr(c.Args[0])
			if err != nil {
				return "", err
			}
		}
		return fmt.Sprintf("go::Chan<%s>::Make(static_cast<std::size_t>(%s))", elem, capacity), nil
	case "len":
		arg, err := l.expr(c.Args[0])
		if err != nil {
			return "", err
		}
		if _, ok := types.Unalias(c.Args[0].Type()).(*types.Slice); ok {
			return fmt.Sprintf("(%s).size()", arg), nil
		}
		if _, ok := types.Unalias(c.Args[0].Type()).(*types.Map); ok {
			return fmt.Sprintf("(%s).size()", arg), nil
		}
		if b, ok := types.Unalias(c.Args[0].Type()).(*types.Basic); ok && b.Info()&types.IsString != 0 {
			return fmt.Sprintf("(%s).size()", arg), nil
		}
		return fmt.Sprintf("(%s).Len()", arg), nil
	case "cap":
		arg, err := l.expr(c.Args[0])
		if err != nil {
			return "", err
		}
		if _, ok := types.Unalias(c.Args[0].Type()).(*types.Slice); ok {
			return fmt.Sprintf("(%s).size()", arg), nil
		}
		return fmt.Sprintf("(%s).Cap()", arg), nil
	case "close", "println", "print":
		return "", unsupported(c.Pos(), "%s 只能作为独立语句", c.Builtin)
	}
	if c.IsConversion {
		target, err := cppType(c.Type(), c.Pos())
		if err != nil {
			return "", err
		}
		if isByteSliceType(c.Type()) ||
			(isStringType(c.Type()) && isByteSliceType(c.Args[0].Type())) {
			arg, err := l.expr(c.Args[0])
			if err != nil {
				return "", err
			}
			return "std::string(" + arg + ")", nil
		}
		if !isNumericBasic(c.Type()) || !isNumericBasic(c.Args[0].Type()) {
			return "", unsupported(c.Pos(), "非数值类型转换（P1 只支持数值互转）")
		}
		arg, err := l.expr(c.Args[0])
		if err != nil {
			return "", err
		}
		return fmt.Sprintf("static_cast<%s>(%s)", target, arg), nil
	}
	fn, err := l.expr(c.Fun)
	if err != nil {
		return "", err
	}
	args := make([]string, 0, len(c.Args))
	for _, a := range c.Args {
		x, err := l.expr(a)
		if err != nil {
			return "", err
		}
		args = append(args, x)
	}
	return fmt.Sprintf("%s(%s)", fn, strings.Join(args, ", ")), nil
}

// ---------------------------------------------------------------------------
// 类型 / 标识符 / 字面量
// ---------------------------------------------------------------------------

func cppType(t types.Type, at Pos) (string, error) {
	if t == nil {
		return "", unsupported(at, "无法确定表达式类型")
	}
	t = types.Unalias(t)
	switch tt := t.(type) {
	case *types.Named:
		obj := tt.Obj()
		if _, isStruct := tt.Underlying().(*types.Struct); isStruct {
			if obj.Pkg() != nil {
				if cpp, ok := stdTypeName(obj.Pkg().Path(), obj.Name()); ok {
					return cpp, nil
				}
			}
			return obj.Name(), nil
		}
		// Go 的 error 接口在生成侧退化为消息字符串（差异见 deviations）。
		if obj.Pkg() == nil && obj.Name() == "error" {
			return "std::string", nil
		}
		if obj.Pkg() != nil {
			if cpp, ok := stdTypeName(obj.Pkg().Path(), obj.Name()); ok {
				return cpp, nil
			}
		}
		return "", unsupported(at, "命名类型 %s（Phase C 只支持 sync/context/time 的已登记类型）", typeName(t))
	case *types.Interface:
		if tt.NumMethods() != 0 {
			return "", unsupported(at, "非空接口 %s（P5 只支持 interface{}）", typeName(t))
		}
		return "std::any", nil
	case *types.Pointer:
		if named, ok := types.Unalias(tt.Elem()).(*types.Named); ok {
			if obj := named.Obj(); obj.Pkg() != nil && obj.Pkg().Path() == "strings" && obj.Name() == "Reader" {
				return "std::string", nil
			}
		}
		return "", unsupported(at, "指针类型 %s（P4 只支持 *strings.Reader）", typeName(t))
	case *types.Map:
		key, err := cppType(tt.Key(), at)
		if err != nil {
			return "", err
		}
		val, err := cppType(tt.Elem(), at)
		if err != nil {
			return "", err
		}
		return "std::unordered_map<" + key + ", " + val + ">", nil
	case *types.Slice:
		if b, ok := tt.Elem().(*types.Basic); ok && b.Kind() == types.Uint8 {
			return "std::string", nil
		}
		elem, err := cppType(tt.Elem(), at)
		if err != nil {
			return "", err
		}
		return "std::vector<" + elem + ">", nil
	case *types.Chan:
		elem, err := cppType(tt.Elem(), at)
		if err != nil {
			return "", err
		}
		return "go::Chan<" + elem + ">", nil
	case *types.Basic:
		switch tt.Kind() {
		case types.Bool, types.UntypedBool:
			return "bool", nil
		case types.Int, types.UntypedInt, types.UntypedRune:
			return "std::int64_t", nil
		case types.Int8:
			return "std::int8_t", nil
		case types.Int16:
			return "std::int16_t", nil
		case types.Int32:
			return "std::int32_t", nil
		case types.Int64:
			return "std::int64_t", nil
		case types.Uint:
			return "std::uint64_t", nil
		case types.Uint8:
			return "std::uint8_t", nil
		case types.Uint16:
			return "std::uint16_t", nil
		case types.Uint32:
			return "std::uint32_t", nil
		case types.Uint64:
			return "std::uint64_t", nil
		case types.Uintptr, types.UnsafePointer:
			return "", unsupported(at, "类型 %s（P1 不支持 uintptr/unsafe.Pointer）", tt.Name())
		case types.Float32:
			return "float", nil
		case types.Float64, types.UntypedFloat:
			return "double", nil
		case types.Complex64, types.Complex128, types.UntypedComplex:
			return "", unsupported(at, "复数类型 %s（P1 不支持）", tt.Name())
		case types.String, types.UntypedString:
			return "std::string", nil
		case types.UntypedNil:
			return "", unsupported(at, "nil 类型（P1 未实现）")
		default:
			return "", unsupported(at, "基本类型 %s（P1 不支持）", tt.Name())
		}
	default:
		return "", unsupported(at, "类型 %s（P1 只支持基本类型与 chan）", typeName(t))
	}
}

func isByteSliceType(t types.Type) bool {
	sl, ok := types.Unalias(t).(*types.Slice)
	if !ok {
		return false
	}
	b, ok := sl.Elem().(*types.Basic)
	return ok && b.Kind() == types.Uint8
}

func isStringType(t types.Type) bool {
	b, ok := types.Unalias(t).(*types.Basic)
	return ok && b.Info()&types.IsString != 0
}

func isNumericBasic(t types.Type) bool {
	if t == nil {
		return false
	}
	b, ok := types.Unalias(t).(*types.Basic)
	return ok && b.Info()&types.IsNumeric != 0
}

func isBlank(e Expr) bool {
	id, ok := e.(*Ident)
	return ok && id.Name == "_"
}

var cppKeywords = map[string]bool{
	"alignas": true, "alignof": true, "and": true, "and_eq": true, "asm": true,
	"auto": true, "bitand": true, "bitor": true, "bool": true, "break": true,
	"case": true, "catch": true, "char": true, "char8_t": true, "char16_t": true,
	"char32_t": true, "class": true, "compl": true, "concept": true, "const": true,
	"consteval": true, "constexpr": true, "constinit": true, "const_cast": true,
	"continue": true, "co_await": true, "co_return": true, "co_yield": true,
	"decltype": true, "default": true, "delete": true, "do": true, "double": true,
	"dynamic_cast": true, "else": true, "enum": true, "explicit": true, "export": true,
	"extern": true, "false": true, "float": true, "for": true, "friend": true,
	"goto": true, "if": true, "inline": true, "int": true, "long": true,
	"mutable": true, "namespace": true, "new": true, "noexcept": true, "not": true,
	"not_eq": true, "nullptr": true, "operator": true, "or": true, "or_eq": true,
	"private": true, "protected": true, "public": true, "register": true,
	"reinterpret_cast": true, "requires": true, "return": true, "short": true,
	"signed": true, "sizeof": true, "static": true, "static_assert": true,
	"static_cast": true, "struct": true, "switch": true, "template": true,
	"this": true, "thread_local": true, "throw": true, "true": true, "try": true,
	"typedef": true, "typeid": true, "typename": true, "union": true,
	"unsigned": true, "using": true, "virtual": true, "void": true,
	"volatile": true, "wchar_t": true, "while": true, "xor": true, "xor_eq": true,
}

var generatedNames = map[string]bool{
	"detail": true, "go_spawn": true, "g_sched": true, "go_main": true,
	"go": true, "sched": true,
}

func cppIdent(name string) string {
	if name == "" {
		return "unnamed"
	}
	needsEscape := cppKeywords[name] || generatedNames[name]
	if strings.HasPrefix(name, "__") || (strings.HasPrefix(name, "_") && len(name) > 1 && name[1] >= 'A' && name[1] <= 'Z') {
		needsEscape = true
	}
	if needsEscape {
		return name + "_"
	}
	return name
}

func sanitizeIdent(name string) string {
	var b strings.Builder
	for _, r := range name {
		if (r >= 'a' && r <= 'z') || (r >= 'A' && r <= 'Z') || (r >= '0' && r <= '9') || r == '_' {
			b.WriteRune(r)
		} else {
			b.WriteByte('_')
		}
	}
	if b.Len() == 0 {
		return "pkg"
	}
	return b.String()
}

func goNumberLiteral(s string) string {
	s = strings.ReplaceAll(s, "_", "")
	if strings.HasPrefix(s, "0o") || strings.HasPrefix(s, "0O") {
		return "0" + s[2:]
	}
	return s
}

func cppStringLiteral(goLit string) (string, error) {
	s, err := strconv.Unquote(goLit)
	if err != nil {
		return "", err
	}
	var b strings.Builder
	b.WriteByte('"')
	for _, r := range s {
		switch r {
		case '\\':
			b.WriteString(`\\`)
		case '"':
			b.WriteString(`\"`)
		case '\n':
			b.WriteString(`\n`)
		case '\t':
			b.WriteString(`\t`)
		case '\r':
			b.WriteString(`\r`)
		default:
			if r < 0x20 || r == 0x7f {
				fmt.Fprintf(&b, `\x%02x`, r)
			} else {
				b.WriteRune(r)
			}
		}
	}
	b.WriteByte('"')
	return b.String(), nil
}
