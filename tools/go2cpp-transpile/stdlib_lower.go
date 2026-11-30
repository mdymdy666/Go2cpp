package main

// 标准库子集 lowering（P2）：fmt / strings / strconv。
//
// Go2Cpp 的 include/go2cpp/fmt.hpp 与 strings.hpp 没有这些 API（实测 grep 无
// Println/Sprintf/ToUpper 等），因此按用户要求**在生成代码里内联等价实现**，
// 不引入第三方库。格式化动词 %d/%s/%v/%w/%t/%f 统一按「参数的 operator<< 文本」
// 填充（Go2Cpp 侧没有反射，%v 等价于默认格式）。

import (
	"go/types"
	"strings"
)

// stdlibHelpers 会插入到每个用到标准库映射的生成 .cpp 顶部。
const stdlibHelpers = `
namespace go2cpp_transpile_stdlib {

inline std::string to_str(const std::string& v) { return v; }
inline std::string to_str(const char* v) { return v ? std::string(v) : std::string(); }
inline std::string to_str(bool v) { return v ? "true" : "false"; }
template <typename T>
std::string to_str(const T& v) {
  std::ostringstream os;
  os << v;
  return os.str();
}

inline std::string go_format(const std::string& format, const std::vector<std::string>& args) {
  std::string out;
  std::size_t ai = 0;
  for (std::size_t i = 0; i < format.size(); ++i) {
    if (format[i] == '%' && i + 1 < format.size()) {
      const char c = format[i + 1];
      if (c == '%') {
        out.push_back('%');
        ++i;
        continue;
      }
      if ((c == 'd' || c == 's' || c == 'v' || c == 'w' || c == 't' || c == 'f') && ai < args.size()) {
        out += args[ai++];
        ++i;
        continue;
      }
    }
    out.push_back(format[i]);
  }
  return out;
}

template <typename... Args>
std::string go_sprintf(const std::string& format, Args&&... args) {
  std::vector<std::string> parts;
  (parts.push_back(to_str(std::forward<Args>(args))), ...);
  return go_format(format, parts);
}

inline std::string any_to_string(const std::any& v) {
  if (v.type() == typeid(std::string)) {
    return std::any_cast<const std::string&>(v);
  }
  if (v.type() == typeid(const char*)) {
    return std::any_cast<const char*>(v);
  }
  if (v.type() == typeid(bool)) {
    return std::any_cast<bool>(v) ? "true" : "false";
  }
  if (v.type() == typeid(int)) {
    return std::to_string(std::any_cast<int>(v));
  }
  if (v.type() == typeid(long)) {
    return std::to_string(std::any_cast<long>(v));
  }
  if (v.type() == typeid(long long)) {
    return std::to_string(std::any_cast<long long>(v));
  }
  if (v.type() == typeid(double)) {
    std::ostringstream os;
    os << std::any_cast<double>(v);
    return os.str();
  }
  return "(any)";
}

inline std::string getenv(const std::string& name) {
  const char* v = std::getenv(name.c_str());
  return v ? std::string(v) : std::string();
}

inline std::string query_escape(const std::string& s) {
  static const char* hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else if (c == ' ') {
      out.push_back('+');
    } else {
      out.push_back('%');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0xF]);
    }
  }
  return out;
}

inline std::string path_join(const std::string& a, const std::string& b) {
  return (std::filesystem::path(a) / b).string();
}

inline std::string path_base(const std::string& p) {
  return std::filesystem::path(p).filename().string();
}

inline std::string path_dir(const std::string& p) {
  return std::filesystem::path(p).parent_path().string();
}

inline bool contains(const std::string& s, const std::string& sub) {
  return s.find(sub) != std::string::npos;
}

inline bool has_prefix(const std::string& s, const std::string& prefix) {
  return s.rfind(prefix, 0) == 0;
}

inline bool has_suffix(const std::string& s, const std::string& suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

inline std::string trim_space(const std::string& s) {
  const char* ws = " \t\n\r\v\f";
  const auto b = s.find_first_not_of(ws);
  if (b == std::string::npos) {
    return std::string();
  }
  const auto e = s.find_last_not_of(ws);
  return s.substr(b, e - b + 1);
}

inline std::string to_upper(std::string s) {
  for (char& c : s) {
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  }
  return s;
}

inline std::string replace_all(std::string s, const std::string& from, const std::string& to) {
  if (from.empty()) {
    return s;
  }
  std::size_t pos = 0;
  while ((pos = s.find(from, pos)) != std::string::npos) {
    s.replace(pos, from.size(), to);
    pos += to.size();
  }
  return s;
}

}  // namespace go2cpp_transpile_stdlib
`

// exprs 求值一组实参。
func (l *lowerer) exprs(args []Expr) ([]string, error) {
	out := make([]string, 0, len(args))
	for _, a := range args {
		s, err := l.expr(a)
		if err != nil {
			return nil, err
		}
		out = append(out, s)
	}
	return out, nil
}

// stdlibCall 把 fmt/strings/strconv 的已登记调用映射为 C++ 表达式；
// handled=false 表示未登记（由调用方继续走通用路径）。
func (l *lowerer) stdlibCall(pkgPath, sel string, c *CallExpr) (string, bool, error) {
	key := pkgPath + "." + sel
	args := func() ([]string, error) { return l.exprs(c.Args) }

	switch key {
	case "fmt.Sprintf":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) == 0 {
			return "", true, unsupported(c.Pos(), "fmt.Sprintf 缺少格式串")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::go_sprintf(" + strings.Join(a, ", ") + ")", true, nil

	case "strings.Contains":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "strings.Contains 需要 2 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::contains(" + a[0] + ", " + a[1] + ")", true, nil

	case "strings.HasPrefix":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "strings.HasPrefix 需要 2 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::has_prefix(" + a[0] + ", " + a[1] + ")", true, nil

	case "strings.HasSuffix":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "strings.HasSuffix 需要 2 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::has_suffix(" + a[0] + ", " + a[1] + ")", true, nil

	case "strings.ToUpper":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "strings.ToUpper 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::to_upper(" + a[0] + ")", true, nil

	case "strings.TrimSpace":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "strings.TrimSpace 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::trim_space(" + a[0] + ")", true, nil

	case "strings.ReplaceAll":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 3 {
			return "", true, unsupported(c.Pos(), "strings.ReplaceAll 需要 3 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::replace_all(" + strings.Join(a, ", ") + ")", true, nil

	case "math.Abs":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "math.Abs 需要 1 个参数")
		}
		return "std::abs(" + a[0] + ")", true, nil

	case "math.Max", "math.Min":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "%s 需要 2 个参数", key)
		}
		fn := "std::max"
		if sel == "Min" {
			fn = "std::min"
		}
		return fn + "(" + a[0] + ", " + a[1] + ")", true, nil

	case "math.Sqrt", "math.Pow":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		fn := "std::sqrt"
		if sel == "Pow" {
			fn = "std::pow"
		}
		return fn + "(" + strings.Join(a, ", ") + ")", true, nil

	case "net/url.QueryEscape":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "url.QueryEscape 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::query_escape(" + a[0] + ")", true, nil

	case "path/filepath.Join":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "filepath.Join 目前只支持 2 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::path_join(" + a[0] + ", " + a[1] + ")", true, nil

	case "path/filepath.Base":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "filepath.Base 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::path_base(" + a[0] + ")", true, nil

	case "path/filepath.Dir":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "filepath.Dir 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::path_dir(" + a[0] + ")", true, nil

	case "os.Getenv":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "os.Getenv 需要 1 个参数")
		}
		l.pkg.NeedsStdlib = true
		return "go2cpp_transpile_stdlib::getenv(" + a[0] + ")", true, nil

	case "os.Exit":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "os.Exit 需要 1 个参数")
		}
		return "std::exit(" + a[0] + ")", true, nil

	case "strconv.Itoa", "strconv.FormatInt":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "%s 需要 1 个参数", key)
		}
		return "std::to_string(" + a[0] + ")", true, nil

	case "errors.Is":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 2 {
			return "", true, unsupported(c.Pos(), "errors.Is 需要 2 个参数")
		}
		return "(" + a[0] + " == " + a[1] + ")", true, nil

	case "errors.New":
		a, err := args()
		if err != nil {
			return "", true, err
		}
		if len(a) != 1 {
			return "", true, unsupported(c.Pos(), "errors.New 需要 1 个参数")
		}
		// Go 的 error 接口在生成侧退化为消息字符串（差异见 deviations）。
		return a[0], true, nil
	}
	return "", false, nil
}

// printCallTo 生成 fmt.Println/Printf 的语句式输出。
func (l *lowerer) printCallTo(c *CallExpr, sel string) error {
	switch sel {
	case "Println":
		if len(c.Args) == 0 {
			l.emit(`std::cout << '\n';`)
			return nil
		}
		parts := []string{"std::cout", "<< std::boolalpha"}
		for i, arg := range c.Args {
			e, err := l.expr(arg)
			if err != nil {
				return err
			}
			if _, isAny := types.Unalias(arg.Type()).(*types.Interface); isAny {
				l.pkg.NeedsStdlib = true
				e = "go2cpp_transpile_stdlib::any_to_string(" + e + ")"
			}
			parts = append(parts, "<< "+e)
			if i != len(c.Args)-1 {
				parts = append(parts, "<< ' '")
			}
		}
		parts = append(parts, `<< '\n'`)
		l.emit("%s;", strings.Join(parts, " "))
		return nil
	case "Printf":
		if len(c.Args) == 0 {
			return unsupported(c.Pos(), "fmt.Printf 缺少格式串")
		}
		a, err := l.exprs(c.Args)
		if err != nil {
			return err
		}
		l.pkg.NeedsStdlib = true
		l.emit("std::cout << go2cpp_transpile_stdlib::go_sprintf(%s);", strings.Join(a, ", "))
		return nil
	}
	return unsupported(c.Pos(), "fmt.%s（P2 只支持 Println/Printf/Sprintf）", sel)
}
