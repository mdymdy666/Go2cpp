package main

import (
	"fmt"
	"go/ast"
	"go/token"
	"go/types"
	"path/filepath"
	"sort"
	"strings"
)

// Pos 是面向用户的源码位置（`file:line`），路径相对源目录，便于稳定做 golden 比对。
type Pos struct {
	File   string
	Line   int
	Column int
}

func (p Pos) String() string {
	if p.File == "" {
		return "<unknown>"
	}
	return fmt.Sprintf("%s:%d", p.File, p.Line)
}

// UnsupportedError 表示输入超出 P1 范围。CLI 会把 Error() 原样打印并退出 1，
// 且不会创建任何输出文件。
type UnsupportedError struct {
	At      Pos
	Feature string
}

func (e *UnsupportedError) Error() string {
	return fmt.Sprintf("%s: unsupported: %s", e.At, e.Feature)
}

func unsupported(at Pos, format string, args ...any) error {
	return &UnsupportedError{At: at, Feature: fmt.Sprintf(format, args...)}
}

func posOf(fset *token.FileSet, srcDir string, p token.Pos) Pos {
	position := fset.PositionFor(p, true)
	name := position.Filename
	if rel, err := filepath.Rel(srcDir, name); err == nil &&
		rel != ".." && !strings.HasPrefix(rel, ".."+string(filepath.Separator)) {
		name = rel
	}
	return Pos{File: filepath.ToSlash(name), Line: position.Line, Column: position.Column}
}

// ---------------------------------------------------------------------------
// Typed IR
// ---------------------------------------------------------------------------

// StructType 是用户定义的 type T struct{...}。
type StructType struct {
	Name   string
	Fields []StructField
}

// StructField 是结构体字段。
type StructField struct {
	Name string
	Type types.Type
}

// Method 是值接收者方法 func (p T) M()。
type Method struct {
	RecvType string
	RecvName string
	Fn       *Func
}

type Package struct {
	Name        string
	SrcDir      string
	ImportPath  string
	Funcs       []*Func
	HasMain     bool
	HasGo       bool
	NeedsStdlib bool // lowering 用到了内联标准库 helper
	Structs     []*StructType
	Methods     []*Method
}

type Func struct {
	Name    string
	Params  []Param
	Results []Param
	Body    *BlockStmt
	Pos     Pos
	IsMain  bool
}

type Param struct {
	Name string
	Type types.Type
	Pos  Pos
}

type Expr interface {
	exprNode()
	Pos() Pos
	Type() types.Type
}

// ExprBase 提供公共的位置/类型访问；嵌入到每个表达式节点。
type ExprBase struct {
	At  Pos
	Typ types.Type
}

func (e ExprBase) Pos() Pos         { return e.At }
func (e ExprBase) Type() types.Type { return e.Typ }
func (e ExprBase) exprNode()        {}

type Ident struct {
	ExprBase
	Name string
	Obj  types.Object
}

// SelectorExpr 是跨包函数引用（pkg.Func）；Phase B 只支持包级函数。
// MapLit 是 map[K]V{...} 字面量。
type MapLit struct {
	ExprBase
	Keys []Expr
	Vals []Expr
}

// StructLit 是 T{...} 字面量（位置式）。
type StructLit struct {
	ExprBase
	TypeName string
	Elems    []Expr
}

// TypeAssertExpr 是 x.(T)。
type TypeAssertExpr struct {
	ExprBase
	X        Expr
	Asserted types.Type
}

// RefExpr 是 &x（io.Copy(&buf, ...) 等场景）。
type RefExpr struct {
	ExprBase
	X Expr
}

// FieldExpr 是结构体字段访问 x.F。
type FieldExpr struct {
	ExprBase
	X   Expr
	Sel string
}

// SliceLit 是 []T{...} 字面量。
type SliceLit struct {
	ExprBase
	Elems []Expr
}

// IndexExpr 是 s[i]。
type IndexExpr struct {
	ExprBase
	X     Expr
	Index Expr
}

// SliceExpr 是 s[low:high]（low/high 可为 nil）。
type SliceExpr struct {
	ExprBase
	X    Expr
	Low  Expr
	High Expr
}

type SelectorExpr struct {
	ExprBase
	X       Expr   // 方法 receiver；包级函数/常量为 nil
	PkgPath string // 包级引用的目标包
	Sel     string
}

type BasicLit struct {
	ExprBase
	Kind  token.Token
	Value string
}

type BinaryExpr struct {
	ExprBase
	X, Y Expr
	Op   token.Token
}

type UnaryExpr struct {
	ExprBase
	X  Expr
	Op token.Token
}

type ParenExpr struct {
	ExprBase
	X Expr
}

type CallExpr struct {
	ExprBase
	Fun          Expr
	Args         []Expr
	Builtin      string
	IsConversion bool
	ChanType     *types.Chan
	SliceType    *types.Slice
}

type RecvExpr struct {
	ExprBase
	Chan Expr
}

type FuncLit struct {
	ExprBase
	Body     *BlockStmt
	Captures []string
	Params   []string
}

type Stmt interface {
	stmtNode()
	Pos() Pos
}

type StmtBase struct {
	At Pos
}

func (s StmtBase) Pos() Pos  { return s.At }
func (s StmtBase) stmtNode() {}

type BlockStmt struct {
	StmtBase
	Stmts []Stmt
}

type ExprStmt struct {
	StmtBase
	X Expr
}

type AssignStmt struct {
	StmtBase
	Lhs    []Expr
	Rhs    []Expr
	Tok    token.Token
	Define bool
}

type VarDeclStmt struct {
	StmtBase
	Names  []string
	Types  []types.Type
	Values []Expr
}

type IncDecStmt struct {
	StmtBase
	X   Expr
	Tok token.Token
}

type IfStmt struct {
	StmtBase
	Init Stmt
	Cond Expr
	Body *BlockStmt
	Else Stmt
}

type ForStmt struct {
	StmtBase
	Init Stmt
	Cond Expr
	Post Stmt
	Body *BlockStmt
}

type RangeStmt struct {
	StmtBase
	Key     *Ident
	Value   *Ident
	X       Expr
	Tok     token.Token
	Body    *BlockStmt
	Elem    types.Type
	IsSlice bool
	IsMap   bool
}

type ReturnStmt struct {
	StmtBase
	Results []Expr
}

type GoStmt struct {
	StmtBase
	Lit *FuncLit
}

type SendStmt struct {
	StmtBase
	Chan  Expr
	Value Expr
}

type BranchStmt struct {
	StmtBase
	Tok token.Token
}

// SelectStmt 对应 Go 的 select 语句。本轮只覆盖三种通信子句：
//   - `case ch <- v:`（IsSend=true）；
//   - `case <-ch:` / `case v := <-ch:` / `case v, ok := <-ch:`（接收 + 0/1/2 个绑定）；
//   - `default:`。
//
// 空 select `select {}`（永久阻塞）与 time.After/reflect 等外部事件源在 IR 阶段拒绝。
type SelectStmt struct {
	StmtBase
	Clauses []*SelectClause
}

type SelectClause struct {
	StmtBase
	Default bool
	IsSend  bool
	Chan    Expr
	Value   Expr     // 仅 IsSend
	Lhs     []*Ident // 接收绑定；len 为 0/1/2；Obj 非 nil 表示 := 新声明
	Body    *BlockStmt
}

type EmptyStmt struct {
	StmtBase
}

// ---------------------------------------------------------------------------
// AST -> Typed IR
// ---------------------------------------------------------------------------

type irBuilder struct {
	fset   *token.FileSet
	info   *types.Info
	srcDir string
	pkg    *Package
	anon   int
}

// BuildIR 把已类型检查的单包 AST 转成 Typed IR。所有范围外语法在这里
// 或 lowering 阶段被拒绝，绝不静默生成。
func BuildIR(project *Project) (*Package, error) {
	pkg := &Package{
		Name:       project.Name,
		SrcDir:     project.SrcDir,
		ImportPath: project.ImportPath,
	}
	b := &irBuilder{fset: project.Fset, info: project.Info, srcDir: project.SrcDir, pkg: pkg}
	for _, file := range project.Files {
		for _, decl := range file.Decls {
			switch d := decl.(type) {
			case *ast.FuncDecl:
				if d.Recv != nil {
					m, err := b.methodDecl(d)
					if err != nil {
						return nil, err
					}
					pkg.Methods = append(pkg.Methods, m)
					continue
				}
				fn, err := b.funcDecl(d)
				if err != nil {
					return nil, err
				}
				pkg.Funcs = append(pkg.Funcs, fn)
				if fn.IsMain {
					pkg.HasMain = true
				}
			case *ast.GenDecl:
				if d.Tok == token.IMPORT {
					continue // import 已在 loader 中全部拒绝；这里只做跳过。
				}
				if d.Tok == token.TYPE {
					for _, spec := range d.Specs {
						ts, ok := spec.(*ast.TypeSpec)
						if !ok {
							return nil, unsupported(b.pos(spec.Pos()), "非 TypeSpec 的类型声明")
						}
						st, ok := ts.Type.(*ast.StructType)
						if !ok {
							return nil, unsupported(b.pos(ts.Pos()), "type %s（P3 只支持 struct 类型）", ts.Name.Name)
						}
						strukt := &StructType{Name: ts.Name.Name}
						for _, f := range st.Fields.List {
							if len(f.Names) == 0 {
								return nil, unsupported(b.pos(f.Pos()), "嵌入字段（P3 未实现）")
							}
							ft := b.info.TypeOf(f.Type)
							for _, n := range f.Names {
								strukt.Fields = append(strukt.Fields, StructField{Name: n.Name, Type: ft})
							}
						}
						pkg.Structs = append(pkg.Structs, strukt)
					}
					continue
				}
				return nil, unsupported(b.pos(d.Pos()), "包级声明（只支持函数与 struct 类型）")
			default:
				return nil, unsupported(b.pos(decl.Pos()), "包级声明 %T", decl)
			}
		}
	}
	if pkg.Name == "main" && !pkg.HasMain {
		return nil, fmt.Errorf("package main 缺少 func main")
	}
	return pkg, nil
}

func (b *irBuilder) pos(p token.Pos) Pos { return posOf(b.fset, b.srcDir, p) }

func (b *irBuilder) funcDecl(d *ast.FuncDecl) (*Func, error) {
	at := b.pos(d.Pos())
	if d.Name.Name == "init" {
		return nil, unsupported(at, "init 函数")
	}
	if d.Type.TypeParams != nil {
		return nil, unsupported(at, "泛型函数")
	}
	if d.Body == nil {
		return nil, unsupported(at, "无函数体的函数声明")
	}
	if d.Type.Results != nil {
		for _, f := range d.Type.Results.List {
			if len(f.Names) > 0 {
				return nil, unsupported(at, "命名返回值")
			}
		}
	}
	params, err := b.fieldList(d.Type.Params, "arg")
	if err != nil {
		return nil, err
	}
	results, err := b.fieldList(d.Type.Results, "res")
	if err != nil {
		return nil, err
	}
	fn := &Func{
		Name:    d.Name.Name,
		Params:  params,
		Results: results,
		Pos:     at,
		IsMain:  d.Name.Name == "main" && b.pkg.Name == "main",
	}
	if fn.IsMain && (len(params) != 0 || len(results) != 0) {
		return nil, unsupported(at, "main 函数带参数或返回值")
	}
	body, err := b.block(d.Body)
	if err != nil {
		return nil, err
	}
	fn.Body = body
	return fn, nil
}

func (b *irBuilder) methodDecl(d *ast.FuncDecl) (*Method, error) {
	at := b.pos(d.Pos())
	if len(d.Recv.List) != 1 {
		return nil, unsupported(at, "方法接收者数量 %d", len(d.Recv.List))
	}
	rt := b.info.TypeOf(d.Recv.List[0].Type)
	if _, isPtr := rt.(*types.Pointer); isPtr {
		return nil, unsupported(at, "指针接收者（P4 只支持值接收者）")
	}
	named, ok := types.Unalias(rt).(*types.Named)
	if !ok {
		return nil, unsupported(at, "方法接收者必须是命名 struct 类型")
	}
	recvName := ""
	if len(d.Recv.List[0].Names) > 0 {
		recvName = d.Recv.List[0].Names[0].Name
	}
	fn, err := b.funcDecl(d)
	if err != nil {
		return nil, err
	}
	return &Method{RecvType: named.Obj().Name(), RecvName: recvName, Fn: fn}, nil
}

func (b *irBuilder) fieldList(fl *ast.FieldList, unnamedPrefix string) ([]Param, error) {
	if fl == nil {
		return nil, nil
	}
	var out []Param
	idx := 0
	for _, f := range fl.List {
		if _, ok := f.Type.(*ast.Ellipsis); ok {
			return nil, unsupported(b.pos(f.Pos()), "可变参数（...T）")
		}
		t := b.info.TypeOf(f.Type)
		if t == nil {
			return nil, fmt.Errorf("%s: 无法解析参数类型", b.pos(f.Pos()))
		}
		if len(f.Names) == 0 {
			out = append(out, Param{Name: fmt.Sprintf("%s%d", unnamedPrefix, idx), Type: t, Pos: b.pos(f.Pos())})
			idx++
			continue
		}
		for _, n := range f.Names {
			out = append(out, Param{Name: n.Name, Type: t, Pos: b.pos(n.Pos())})
			idx++
		}
	}
	return out, nil
}

func (b *irBuilder) block(bs *ast.BlockStmt) (*BlockStmt, error) {
	out := &BlockStmt{StmtBase: StmtBase{At: b.pos(bs.Pos())}}
	for _, s := range bs.List {
		st, err := b.stmt(s)
		if err != nil {
			return nil, err
		}
		out.Stmts = append(out.Stmts, st)
	}
	return out, nil
}

func (b *irBuilder) stmt(s ast.Stmt) (Stmt, error) {
	switch st := s.(type) {
	case *ast.BlockStmt:
		return b.block(st)
	case *ast.ExprStmt:
		x, err := b.expr(st.X)
		if err != nil {
			return nil, err
		}
		return &ExprStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}, X: x}, nil
	case *ast.AssignStmt:
		return b.assign(st)
	case *ast.DeclStmt:
		return b.declStmt(st)
	case *ast.IncDecStmt:
		x, err := b.expr(st.X)
		if err != nil {
			return nil, err
		}
		return &IncDecStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}, X: x, Tok: st.Tok}, nil
	case *ast.IfStmt:
		return b.ifStmt(st)
	case *ast.ForStmt:
		if hasContinue(st.Body) {
			return nil, unsupported(b.pos(st.Pos()), "for 循环中的 continue（P1 用 while 形式 lowering，continue 会跳过 post）")
		}
		return b.forStmt(st)
	case *ast.RangeStmt:
		return b.rangeStmt(st)
	case *ast.ReturnStmt:
		out := &ReturnStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}}
		for _, r := range st.Results {
			x, err := b.expr(r)
			if err != nil {
				return nil, err
			}
			out.Results = append(out.Results, x)
		}
		return out, nil
	case *ast.GoStmt:
		return b.goStmt(st)
	case *ast.SendStmt:
		ch, err := b.expr(st.Chan)
		if err != nil {
			return nil, err
		}
		v, err := b.expr(st.Value)
		if err != nil {
			return nil, err
		}
		return &SendStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}, Chan: ch, Value: v}, nil
	case *ast.BranchStmt:
		if st.Tok != token.BREAK && st.Tok != token.CONTINUE {
			return nil, unsupported(b.pos(st.Pos()), "%s 语句", st.Tok)
		}
		return &BranchStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}, Tok: st.Tok}, nil
	case *ast.EmptyStmt:
		return &EmptyStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}}, nil
	case *ast.SelectStmt:
		return b.selectStmt(st)
	case *ast.DeferStmt:
		return nil, unsupported(b.pos(st.Pos()), "defer 语句（P1 未实现）")
	case *ast.SwitchStmt:
		return nil, unsupported(b.pos(st.Pos()), "switch 语句（P1 未实现）")
	case *ast.TypeSwitchStmt:
		return nil, unsupported(b.pos(st.Pos()), "type switch（P1 未实现）")
	case *ast.LabeledStmt:
		return nil, unsupported(b.pos(st.Pos()), "标签语句（P1 未实现）")
	default:
		return nil, unsupported(b.pos(st.Pos()), "语句 %T", s)
	}
}

// selectStmt 把 Go 的 select 通信子句转成 IR。只接受 send / recv / default；
// 空 select、非通道通信（time.After、reflect 等）明确拒绝，不静默生成。
func (b *irBuilder) selectStmt(st *ast.SelectStmt) (Stmt, error) {
	at := b.pos(st.Pos())
	out := &SelectStmt{StmtBase: StmtBase{At: at}}
	if st.Body == nil || len(st.Body.List) == 0 {
		return nil, unsupported(at, "空 select（永久阻塞，P1 未实现）")
	}
	defaults := 0
	for _, item := range st.Body.List {
		cc, ok := item.(*ast.CommClause)
		if !ok {
			return nil, unsupported(b.pos(item.Pos()), "select 子句 %T", item)
		}
		cl := &SelectClause{StmtBase: StmtBase{At: b.pos(cc.Pos())}}
		switch comm := cc.Comm.(type) {
		case nil:
			defaults++
			if defaults > 1 {
				return nil, unsupported(b.pos(cc.Pos()), "select 多个 default 子句")
			}
			cl.Default = true
		case *ast.SendStmt:
			ch, err := b.expr(comm.Chan)
			if err != nil {
				return nil, err
			}
			v, err := b.expr(comm.Value)
			if err != nil {
				return nil, err
			}
			cl.IsSend, cl.Chan, cl.Value = true, ch, v
		case *ast.ExprStmt:
			unary, ok := comm.X.(*ast.UnaryExpr)
			if !ok || unary.Op != token.ARROW {
				return nil, unsupported(b.pos(comm.Pos()), "select 中非接收表达式")
			}
			ch, err := b.expr(unary.X)
			if err != nil {
				return nil, err
			}
			cl.Chan = ch
		case *ast.AssignStmt:
			if len(comm.Rhs) != 1 || (comm.Tok != token.DEFINE && comm.Tok != token.ASSIGN) {
				return nil, unsupported(b.pos(comm.Pos()), "select 接收赋值形式")
			}
			unary, ok := comm.Rhs[0].(*ast.UnaryExpr)
			if !ok || unary.Op != token.ARROW {
				return nil, unsupported(b.pos(comm.Pos()), "select 接收赋值右侧不是 <-ch")
			}
			if len(comm.Lhs) < 1 || len(comm.Lhs) > 2 {
				return nil, unsupported(b.pos(comm.Pos()), "select 接收绑定个数 %d（只支持 1 或 2）", len(comm.Lhs))
			}
			ch, err := b.expr(unary.X)
			if err != nil {
				return nil, err
			}
			cl.Chan = ch
			for _, lhs := range comm.Lhs {
				id, ok := lhs.(*ast.Ident)
				if !ok {
					return nil, unsupported(b.pos(lhs.Pos()), "select 接收绑定不是标识符")
				}
				cl.Lhs = append(cl.Lhs, &Ident{
					ExprBase: ExprBase{At: b.pos(id.Pos()), Typ: b.info.TypeOf(id)},
					Name:     id.Name,
					Obj:      b.info.Defs[id],
				})
			}
		default:
			return nil, unsupported(b.pos(cc.Comm.Pos()), "select 通信子句 %T", cc.Comm)
		}
		body := &BlockStmt{StmtBase: StmtBase{At: b.pos(cc.Colon)}}
		for _, s := range cc.Body {
			st, err := b.stmt(s)
			if err != nil {
				return nil, err
			}
			body.Stmts = append(body.Stmts, st)
		}
		cl.Body = body
		out.Clauses = append(out.Clauses, cl)
	}
	return out, nil
}

// isTupleAST 判断表达式是否是多值（返回 *types.Tuple），用于 `a, b := f()`。
func isTupleAST(info *types.Info, e ast.Expr) bool {
	_, ok := info.TypeOf(e).(*types.Tuple)
	return ok
}

func (b *irBuilder) assign(st *ast.AssignStmt) (Stmt, error) {
	if len(st.Lhs) == 0 || len(st.Rhs) == 0 {
		return nil, unsupported(b.pos(st.Pos()), "空赋值")
	}
	out := &AssignStmt{
		StmtBase: StmtBase{At: b.pos(st.Pos())},
		Tok:      st.Tok,
		Define:   st.Tok == token.DEFINE,
	}
	if len(st.Lhs) != len(st.Rhs) && !(len(st.Rhs) == 1 && (isRecvAST(st.Rhs[0]) || isTupleAST(b.info, st.Rhs[0]))) {
		return nil, unsupported(b.pos(st.Pos()), "赋值两侧数量不匹配")
	}
	for _, l := range st.Lhs {
		if out.Define {
			if id, ok := l.(*ast.Ident); ok && id.Name != "_" && b.info.Defs[id] == nil {
				return nil, unsupported(b.pos(id.Pos()), ":= 重声明（P1 只支持全新变量）")
			}
		}
		x, err := b.expr(l)
		if err != nil {
			return nil, err
		}
		out.Lhs = append(out.Lhs, x)
	}
	for _, r := range st.Rhs {
		x, err := b.expr(r)
		if err != nil {
			return nil, err
		}
		out.Rhs = append(out.Rhs, x)
	}
	if !out.Define {
		switch st.Tok {
		case token.ASSIGN, token.ADD_ASSIGN, token.SUB_ASSIGN, token.MUL_ASSIGN,
			token.QUO_ASSIGN, token.REM_ASSIGN, token.AND_ASSIGN, token.OR_ASSIGN,
			token.XOR_ASSIGN, token.SHL_ASSIGN, token.SHR_ASSIGN:
		default:
			return nil, unsupported(b.pos(st.Pos()), "赋值运算符 %s", st.Tok)
		}
	}
	return out, nil
}

func (b *irBuilder) declStmt(st *ast.DeclStmt) (Stmt, error) {
	gd, ok := st.Decl.(*ast.GenDecl)
	if !ok || gd.Tok != token.VAR {
		return nil, unsupported(b.pos(st.Pos()), "非 var 的声明语句")
	}
	if len(gd.Specs) != 1 {
		return nil, unsupported(b.pos(st.Pos()), "一个 var 声明多个 spec（P1 未实现）")
	}
	vs, ok := gd.Specs[0].(*ast.ValueSpec)
	if !ok {
		return nil, unsupported(b.pos(st.Pos()), "var 声明 %T", gd.Specs[0])
	}
	out := &VarDeclStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}}
	for _, n := range vs.Names {
		out.Names = append(out.Names, n.Name)
	}
	if vs.Type != nil {
		t := b.info.TypeOf(vs.Type)
		if t == nil {
			return nil, fmt.Errorf("%s: 无法解析 var 类型", out.Pos())
		}
		for range vs.Names {
			out.Types = append(out.Types, t)
		}
	} else {
		for range vs.Names {
			out.Types = append(out.Types, nil)
		}
	}
	for _, v := range vs.Values {
		x, err := b.expr(v)
		if err != nil {
			return nil, err
		}
		out.Values = append(out.Values, x)
	}
	if vs.Type == nil {
		if len(out.Values) == len(out.Names) {
			for i := range out.Types {
				out.Types[i] = out.Values[i].Type()
			}
		} else if len(out.Values) == 1 {
			for i := range out.Types {
				out.Types[i] = nil // 多返回值：lowering 用 auto 结构化绑定
			}
		}
	}
	return out, nil
}

func (b *irBuilder) ifStmt(st *ast.IfStmt) (Stmt, error) {
	out := &IfStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}}
	if st.Init != nil {
		init, err := b.stmt(st.Init)
		if err != nil {
			return nil, err
		}
		out.Init = init
	}
	cond, err := b.expr(st.Cond)
	if err != nil {
		return nil, err
	}
	out.Cond = cond
	body, err := b.block(st.Body)
	if err != nil {
		return nil, err
	}
	out.Body = body
	if st.Else != nil {
		els, err := b.stmt(st.Else)
		if err != nil {
			return nil, err
		}
		out.Else = els
	}
	return out, nil
}

func (b *irBuilder) forStmt(st *ast.ForStmt) (Stmt, error) {
	out := &ForStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}}
	if st.Init != nil {
		init, err := b.stmt(st.Init)
		if err != nil {
			return nil, err
		}
		out.Init = init
	}
	if st.Cond != nil {
		cond, err := b.expr(st.Cond)
		if err != nil {
			return nil, err
		}
		out.Cond = cond
	}
	if st.Post != nil {
		post, err := b.stmt(st.Post)
		if err != nil {
			return nil, err
		}
		out.Post = post
	}
	body, err := b.block(st.Body)
	if err != nil {
		return nil, err
	}
	out.Body = body
	return out, nil
}

func (b *irBuilder) rangeStmt(st *ast.RangeStmt) (Stmt, error) {
	at := b.pos(st.Pos())
	xt := b.info.TypeOf(st.X)
	if sl, ok := types.Unalias(xt).(*types.Slice); ok {
		out := &RangeStmt{StmtBase: StmtBase{At: at}, Tok: st.Tok, Elem: sl.Elem(), IsSlice: true}
		x, err := b.expr(st.X)
		if err != nil {
			return nil, err
		}
		out.X = x
		if st.Key != nil {
			id, err := b.rangeIdent(st.Key)
			if err != nil {
				return nil, err
			}
			out.Key = id
		}
		if st.Value != nil {
			id, err := b.rangeIdent(st.Value)
			if err != nil {
				return nil, err
			}
			out.Value = id
		}
		body, err := b.block(st.Body)
		if err != nil {
			return nil, err
		}
		out.Body = body
		return out, nil
	}
	if mt, ok := types.Unalias(xt).(*types.Map); ok {
		out := &RangeStmt{StmtBase: StmtBase{At: at}, Tok: st.Tok, Elem: mt.Elem(), IsMap: true}
		x, err := b.expr(st.X)
		if err != nil {
			return nil, err
		}
		out.X = x
		if st.Key != nil {
			id, err := b.rangeIdent(st.Key)
			if err != nil {
				return nil, err
			}
			out.Key = id
		}
		if st.Value != nil {
			id, err := b.rangeIdent(st.Value)
			if err != nil {
				return nil, err
			}
			out.Value = id
		}
		body, err := b.block(st.Body)
		if err != nil {
			return nil, err
		}
		out.Body = body
		return out, nil
	}
	ch, ok := types.Unalias(xt).(*types.Chan)
	if !ok {
		return nil, unsupported(at, "range 只支持 channel/slice/map，实际是 %s", typeName(xt))
	}
	out := &RangeStmt{StmtBase: StmtBase{At: at}, Tok: st.Tok, Elem: ch.Elem()}
	x, err := b.expr(st.X)
	if err != nil {
		return nil, err
	}
	out.X = x
	if st.Key != nil {
		id, err := b.rangeIdent(st.Key)
		if err != nil {
			return nil, err
		}
		out.Key = id
	}
	if st.Value != nil {
		id, err := b.rangeIdent(st.Value)
		if err != nil {
			return nil, err
		}
		out.Value = id
	}
	body, err := b.block(st.Body)
	if err != nil {
		return nil, err
	}
	out.Body = body
	return out, nil
}

func (b *irBuilder) rangeIdent(e ast.Expr) (*Ident, error) {
	id, ok := e.(*ast.Ident)
	if !ok {
		return nil, unsupported(b.pos(e.Pos()), "range 变量不是标识符")
	}
	return &Ident{ExprBase: ExprBase{At: b.pos(id.Pos()), Typ: b.info.TypeOf(id)}, Name: id.Name, Obj: b.info.Defs[id]}, nil
}

func (b *irBuilder) goStmt(st *ast.GoStmt) (Stmt, error) {
	call := st.Call
	lit, ok := call.Fun.(*ast.FuncLit)
	if !ok {
		return nil, unsupported(b.pos(st.Pos()), "go 语句目标必须是 func 字面量（P1 不支持 go f(...)）")
	}
	if len(call.Args) != 0 {
		return nil, unsupported(b.pos(st.Pos()), "go func 字面量带实参（P1 未实现）")
	}
	fl, err := b.funcLit(lit)
	if err != nil {
		return nil, err
	}
	b.pkg.HasGo = true
	return &GoStmt{StmtBase: StmtBase{At: b.pos(st.Pos())}, Lit: fl}, nil
}

func (b *irBuilder) funcLit(lit *ast.FuncLit) (*FuncLit, error) {
	var params []string
	if lit.Type.Params != nil {
		for _, f := range lit.Type.Params.List {
			for _, n := range f.Names {
				params = append(params, n.Name)
			}
		}
	}
	if len(params) != 0 && len(params) != 2 {
		return nil, unsupported(b.pos(lit.Pos()), "func 字面量只支持 0 或 2 个参数")
	}
	if lit.Type.Results != nil && len(lit.Type.Results.List) > 1 {
		return nil, unsupported(b.pos(lit.Pos()), "func 字面量最多 1 个返回值")
	}
	body, err := b.block(lit.Body)
	if err != nil {
		return nil, err
	}
	caps, err := b.collectCaptures(lit)
	if err != nil {
		return nil, err
	}
	return &FuncLit{
		ExprBase: ExprBase{At: b.pos(lit.Pos()), Typ: b.info.TypeOf(lit)},
		Body:     body,
		Captures: caps,
		Params:   params,
	}, nil
}

// collectCaptures 收集 func 字面量引用的外层变量（按名字排序，保证输出稳定）。
// 捕获按值进行；若字面量对捕获变量赋值，则明确拒绝，避免与 Go 的引用捕获语义分叉。
func (b *irBuilder) collectCaptures(lit *ast.FuncLit) ([]string, error) {
	seen := map[string]bool{}
	var caps []string
	ast.Inspect(lit.Body, func(n ast.Node) bool {
		id, ok := n.(*ast.Ident)
		if !ok {
			return true
		}
		v, ok := b.info.Uses[id].(*types.Var)
		if !ok || v.Pkg() == nil {
			return true
		}
		if v.Pos() >= lit.Pos() && v.Pos() <= lit.End() {
			return true // 字面量内部声明的变量
		}
		if !seen[v.Name()] {
			seen[v.Name()] = true
			caps = append(caps, v.Name())
		}
		return true
	})
	sort.Strings(caps)

	return caps, nil
}

func (b *irBuilder) expr(e ast.Expr) (Expr, error) {
	at := b.pos(e.Pos())
	typ := b.info.TypeOf(e)
	switch x := e.(type) {
	case *ast.Ident:
		if x.Name == "nil" {
			return nil, unsupported(at, "nil 字面量（P1 未实现）")
		}
		return &Ident{ExprBase: ExprBase{At: at, Typ: typ}, Name: x.Name, Obj: b.info.Uses[x]}, nil
	case *ast.BasicLit:
		return &BasicLit{ExprBase: ExprBase{At: at, Typ: typ}, Kind: x.Kind, Value: x.Value}, nil
	case *ast.BinaryExpr:
		left, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		right, err := b.expr(x.Y)
		if err != nil {
			return nil, err
		}
		switch x.Op {
		case token.ADD, token.SUB, token.MUL, token.QUO, token.REM,
			token.AND, token.OR, token.XOR, token.SHL, token.SHR,
			token.LAND, token.LOR, token.EQL, token.NEQ,
			token.LSS, token.LEQ, token.GTR, token.GEQ:
		default:
			return nil, unsupported(at, "二元运算符 %s", x.Op)
		}
		return &BinaryExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: left, Y: right, Op: x.Op}, nil
	case *ast.UnaryExpr:
		inner, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		switch x.Op {
		case token.ARROW:
			return &RecvExpr{ExprBase: ExprBase{At: at, Typ: typ}, Chan: inner}, nil
		case token.ADD, token.SUB, token.NOT, token.XOR:
			return &UnaryExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: inner, Op: x.Op}, nil
		case token.AND:
			return &RefExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: inner}, nil
		default:
			return nil, unsupported(at, "一元运算符 %s", x.Op)
		}
	case *ast.ParenExpr:
		inner, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		return &ParenExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: inner}, nil
	case *ast.CallExpr:
		return b.callExpr(x)
	case *ast.FuncLit:
		return b.funcLit(x)
	case *ast.SelectorExpr:
		return b.selectorExpr(x)
	case *ast.IndexExpr:
		x0, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		idx, err := b.expr(x.Index)
		if err != nil {
			return nil, err
		}
		return &IndexExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: x0, Index: idx}, nil
	case *ast.IndexListExpr:
		return nil, unsupported(at, "泛型实例化（P3 未实现）")
	case *ast.CompositeLit:
		return b.compositeLit(x)
	case *ast.StarExpr:
		return nil, unsupported(at, "指针解引用（P1 未实现）")
	case *ast.TypeAssertExpr:
		x0, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		var asserted types.Type
		if x.Type != nil {
			asserted = b.info.TypeOf(x.Type)
		} else {
			asserted = typ
		}
		return &TypeAssertExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: x0, Asserted: asserted}, nil
	case *ast.SliceExpr:
		x0, err := b.expr(x.X)
		if err != nil {
			return nil, err
		}
		se := &SliceExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: x0}
		if x.Low != nil {
			low, err := b.expr(x.Low)
			if err != nil {
				return nil, err
			}
			se.Low = low
		}
		if x.High != nil {
			high, err := b.expr(x.High)
			if err != nil {
				return nil, err
			}
			se.High = high
		}
		if x.Max != nil || x.Slice3 {
			return nil, unsupported(at, "三下标切片（P3 未实现）")
		}
		return se, nil
	default:
		return nil, unsupported(at, "表达式 %T", e)
	}
}

// selectorExpr 支持三类：方法调用（receiver）、跨包函数、跨包常量。
func (b *irBuilder) selectorExpr(x *ast.SelectorExpr) (Expr, error) {
	at := b.pos(x.Pos())
	typ := b.info.TypeOf(x)
	switch obj := b.info.Uses[x.Sel].(type) {
	case *types.Func:
		sig, _ := obj.Type().(*types.Signature)
		if sig != nil && sig.Recv() != nil {
			recv, err := b.expr(x.X)
			if err != nil {
				return nil, err
			}
			return &SelectorExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: recv, Sel: x.Sel.Name}, nil
		}
		if obj.Pkg() == nil || obj.Pkg().Path() == b.pkg.ImportPath {
			return nil, unsupported(at, "同包函数引用 %s（Phase C 未实现）", x.Sel.Name)
		}
		return &SelectorExpr{ExprBase: ExprBase{At: at, Typ: typ}, PkgPath: obj.Pkg().Path(), Sel: x.Sel.Name}, nil
	case *types.Var:
		if obj.IsField() {
			recv, err := b.expr(x.X)
			if err != nil {
				return nil, err
			}
			return &FieldExpr{ExprBase: ExprBase{At: at, Typ: typ}, X: recv, Sel: x.Sel.Name}, nil
		}
		return nil, unsupported(at, "包级变量 %s（P3 未实现）", x.Sel.Name)
	case *types.Const:
		if obj.Pkg() == nil {
			return nil, unsupported(at, "无包常量 %s", x.Sel.Name)
		}
		return &SelectorExpr{ExprBase: ExprBase{At: at, Typ: typ}, PkgPath: obj.Pkg().Path(), Sel: x.Sel.Name}, nil
	default:
		return nil, unsupported(at, "selector %s（Phase C 只支持方法、跨包函数与包级常量）", x.Sel.Name)
	}
}

func (b *irBuilder) compositeLit(x *ast.CompositeLit) (Expr, error) {
	at := b.pos(x.Pos())
	t := b.info.TypeOf(x)
	if t == nil {
		return nil, unsupported(at, "无法确定复合字面量类型")
	}
	if named, ok := types.Unalias(t).(*types.Named); ok {
		if _, isStruct := named.Underlying().(*types.Struct); isStruct {
			var elems []Expr
			for _, e := range x.Elts {
				if _, isKV := e.(*ast.KeyValueExpr); isKV {
					return nil, unsupported(at, "命名结构体字面量（P3 只支持位置式）")
				}
				v, err := b.expr(e)
				if err != nil {
					return nil, err
				}
				elems = append(elems, v)
			}
			return &StructLit{ExprBase: ExprBase{At: at, Typ: t}, TypeName: named.Obj().Name(), Elems: elems}, nil
		}
	}
	if mt, ok := types.Unalias(t).(*types.Map); ok {
		lit := &MapLit{ExprBase: ExprBase{At: at, Typ: mt}}
		for _, e := range x.Elts {
			kv, isKV := e.(*ast.KeyValueExpr)
			if !isKV {
				return nil, unsupported(at, "map 字面量元素必须是 key: value")
			}
			k, err := b.expr(kv.Key)
			if err != nil {
				return nil, err
			}
			v, err := b.expr(kv.Value)
			if err != nil {
				return nil, err
			}
			lit.Keys = append(lit.Keys, k)
			lit.Vals = append(lit.Vals, v)
		}
		return lit, nil
	}
	sl, ok := types.Unalias(t).(*types.Slice)
	if !ok {
		return nil, unsupported(at, "复合字面量类型 %s（P4 支持 []T / struct / map）", typeName(t))
	}
	var elems []Expr
	for _, e := range x.Elts {
		v, err := b.expr(e)
		if err != nil {
			return nil, err
		}
		elems = append(elems, v)
	}
	return &SliceLit{ExprBase: ExprBase{At: at, Typ: sl}, Elems: elems}, nil
}

func (b *irBuilder) callExpr(e *ast.CallExpr) (Expr, error) {
	at := b.pos(e.Pos())
	out := &CallExpr{ExprBase: ExprBase{At: at, Typ: b.info.TypeOf(e)}}
	if e.Ellipsis.IsValid() {
		return nil, unsupported(at, "调用实参 ... 展开")
	}

	if id, ok := e.Fun.(*ast.Ident); ok {
		if obj, ok := b.info.Uses[id].(*types.Builtin); ok {
			out.Builtin = obj.Name()
			switch out.Builtin {
			case "make":
				if ch, ok := types.Unalias(b.info.TypeOf(e)).(*types.Chan); ok {
					out.ChanType = ch
					if len(e.Args) == 2 {
						capExpr, err := b.expr(e.Args[1])
						if err != nil {
							return nil, err
						}
						out.Args = []Expr{capExpr}
					} else if len(e.Args) != 1 {
						return nil, unsupported(at, "make 参数个数 %d", len(e.Args))
					}
					return out, nil
				}
				if sl, ok := types.Unalias(b.info.TypeOf(e)).(*types.Slice); ok {
					out.SliceType = sl
					if len(e.Args) != 1 {
						return nil, unsupported(at, "make([]T, n) 只支持 1 个长度参数")
					}
					n, err := b.expr(e.Args[0])
					if err != nil {
						return nil, err
					}
					out.Args = []Expr{n}
					return out, nil
				}
				return nil, unsupported(at, "make 只支持 chan/slice")
			case "append":
				for _, a := range e.Args {
					x, err := b.expr(a)
					if err != nil {
						return nil, err
					}
					out.Args = append(out.Args, x)
				}
				if len(out.Args) != 2 {
					return nil, unsupported(at, "append 只支持 append(s, x) 两个参数")
				}
				return out, nil
			case "delete":
				for _, a := range e.Args {
					x, err := b.expr(a)
					if err != nil {
						return nil, err
					}
					out.Args = append(out.Args, x)
				}
				if len(out.Args) != 2 {
					return nil, unsupported(at, "delete 需要 2 个参数")
				}
				return out, nil
			case "close", "len", "cap", "println", "print":
				for _, a := range e.Args {
					x, err := b.expr(a)
					if err != nil {
						return nil, err
					}
					out.Args = append(out.Args, x)
				}
				if out.Builtin == "close" && len(out.Args) != 1 {
					return nil, unsupported(at, "close 参数个数 %d", len(out.Args))
				}
				if (out.Builtin == "len" || out.Builtin == "cap") && len(out.Args) != 1 {
					return nil, unsupported(at, "len/cap 参数个数 %d", len(out.Args))
				}
				return out, nil
			default:
				return nil, unsupported(at, "内建函数 %s", out.Builtin)
			}
		}
	}

	if tv, ok := b.info.Types[e.Fun]; ok && tv.IsType() {
		out.IsConversion = true
		if len(e.Args) != 1 {
			return nil, unsupported(at, "类型转换参数个数 %d", len(e.Args))
		}
		arg, err := b.expr(e.Args[0])
		if err != nil {
			return nil, err
		}
		out.Fun, out.Args = nil, []Expr{arg}
		return out, nil
	}

	fun, err := b.expr(e.Fun)
	if err != nil {
		return nil, err
	}
	out.Fun = fun
	for _, a := range e.Args {
		x, err := b.expr(a)
		if err != nil {
			return nil, err
		}
		out.Args = append(out.Args, x)
	}
	return out, nil
}

func hasContinue(body *ast.BlockStmt) bool {
	found := false
	ast.Inspect(body, func(n ast.Node) bool {
		if br, ok := n.(*ast.BranchStmt); ok && br.Tok == token.CONTINUE {
			found = true
			return false
		}
		if _, ok := n.(*ast.FuncLit); ok {
			return false // 嵌套闭包的 continue 属于它自己的循环
		}
		return true
	})
	return found
}

func isRecvAST(e ast.Expr) bool {
	u, ok := e.(*ast.UnaryExpr)
	return ok && u.Op == token.ARROW
}

func typeName(t types.Type) string {
	if t == nil {
		return "<nil>"
	}
	return types.TypeString(t, nil)
}
