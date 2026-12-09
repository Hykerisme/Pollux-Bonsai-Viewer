#include "expr_eval.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <sstream>

namespace pollux {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 6.28318530717958647692;
constexpr double kEulerE = 2.71828182845904523536;

enum class TokKind {
    End,
    Number,
    Ident,
    VarRef, // ${key}
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Caret,
    Bang,
    LParen,
    RParen,
    Comma,
    Question,
    Colon,
    Lt,
    Le,
    Gt,
    Ge,
    Eq,
    Ne,
    And,
    Or
};

struct Token {
    TokKind kind = TokKind::End;
    std::string text;
    double number = 0.0;
    size_t pos = 0;
};

class Lexer {
public:
    explicit Lexer(const std::string& s) : s_(s) {}

    bool tokenize(std::vector<Token>& out, std::string& err) {
        out.clear();
        size_t i = 0;
        const size_t n = s_.size();

        while (i < n) {
            if (std::isspace(static_cast<unsigned char>(s_[i]))) {
                ++i;
                continue;
            }

            size_t start = i;
            char ch = s_[i];

            // ${var_name}
            if (ch == '$' && i + 1 < n && s_[i + 1] == '{') {
                i += 2;
                size_t name_start = i;
                while (i < n && s_[i] != '}') {
                    ++i;
                }
                if (i >= n || s_[i] != '}') {
                    err = "位置 " + std::to_string(start) + ": 缺少 '}' 闭合变量引用";
                    return false;
                }
                std::string key = s_.substr(name_start, i - name_start);
                // trim spaces inside ${ ... }
                size_t l = 0;
                while (l < key.size() && std::isspace(static_cast<unsigned char>(key[l]))) ++l;
                size_t r = key.size();
                while (r > l && std::isspace(static_cast<unsigned char>(key[r - 1]))) --r;
                key = key.substr(l, r - l);
                if (key.empty()) {
                    err = "位置 " + std::to_string(start) + ": 变量名不能为空";
                    return false;
                }
                ++i; // consume '}'
                out.push_back({TokKind::VarRef, key, 0.0, start});
                continue;
            }

            // Number (int, float, scientific)
            if (std::isdigit(static_cast<unsigned char>(ch)) ||
                (ch == '.' && i + 1 < n && std::isdigit(static_cast<unsigned char>(s_[i + 1])))) {
                const char* begin_ptr = s_.c_str() + i;
                char* end_ptr = nullptr;
                double val = std::strtod(begin_ptr, &end_ptr);
                if (end_ptr == begin_ptr) {
                    err = "位置 " + std::to_string(start) + ": 无效数字";
                    return false;
                }
                i = static_cast<size_t>(end_ptr - s_.c_str());
                out.push_back({TokKind::Number, s_.substr(start, i - start), val, start});
                continue;
            }

            // Identifier (function or constant)
            if (std::isalpha(static_cast<unsigned char>(ch)) || ch == '_') {
                while (i < n && (std::isalnum(static_cast<unsigned char>(s_[i])) || s_[i] == '_')) {
                    ++i;
                }
                out.push_back({TokKind::Ident, s_.substr(start, i - start), 0.0, start});
                continue;
            }

            // Two-char operators
            if (i + 1 < n) {
                char nxt = s_[i + 1];
                if (ch == '<' && nxt == '=') { out.push_back({TokKind::Le, "<=", 0, start}); i += 2; continue; }
                if (ch == '>' && nxt == '=') { out.push_back({TokKind::Ge, ">=", 0, start}); i += 2; continue; }
                if (ch == '=' && nxt == '=') { out.push_back({TokKind::Eq, "==", 0, start}); i += 2; continue; }
                if (ch == '!' && nxt == '=') { out.push_back({TokKind::Ne, "!=", 0, start}); i += 2; continue; }
                if (ch == '&' && nxt == '&') { out.push_back({TokKind::And, "&&", 0, start}); i += 2; continue; }
                if (ch == '|' && nxt == '|') { out.push_back({TokKind::Or, "||", 0, start}); i += 2; continue; }
            }

            // Single-char operators
            ++i;
            switch (ch) {
                case '+': out.push_back({TokKind::Plus, "+", 0, start}); break;
                case '-': out.push_back({TokKind::Minus, "-", 0, start}); break;
                case '*': out.push_back({TokKind::Star, "*", 0, start}); break;
                case '/': out.push_back({TokKind::Slash, "/", 0, start}); break;
                case '%': out.push_back({TokKind::Percent, "%", 0, start}); break;
                case '^': out.push_back({TokKind::Caret, "^", 0, start}); break;
                case '!': out.push_back({TokKind::Bang, "!", 0, start}); break;
                case '(': out.push_back({TokKind::LParen, "(", 0, start}); break;
                case ')': out.push_back({TokKind::RParen, ")", 0, start}); break;
                case ',': out.push_back({TokKind::Comma, ",", 0, start}); break;
                case '?': out.push_back({TokKind::Question, "?", 0, start}); break;
                case ':': out.push_back({TokKind::Colon, ":", 0, start}); break;
                case '<': out.push_back({TokKind::Lt, "<", 0, start}); break;
                case '>': out.push_back({TokKind::Gt, ">", 0, start}); break;
                default:
                    err = "位置 " + std::to_string(start) + ": 无法识别的字符 '" + std::string(1, ch) + "'";
                    return false;
            }
        }

        out.push_back({TokKind::End, "", 0.0, n});
        return true;
    }

private:
    const std::string& s_;
};

std::string to_lower(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool is_known_func(const std::string& name, int& min_args, int& max_args) {
    if (name == "sin" || name == "cos" || name == "tan" ||
        name == "asin" || name == "acos" || name == "atan" ||
        name == "sinh" || name == "cosh" || name == "tanh" ||
        name == "sind" || name == "cosd" || name == "tand" ||
        name == "rad" || name == "deg" || name == "deg2rad" || name == "rad2deg" ||
        name == "sqrt" || name == "cbrt" || name == "exp" ||
        name == "log" || name == "ln" || name == "log10" || name == "log2" ||
        name == "abs" || name == "fabs" || name == "floor" || name == "ceil" ||
        name == "round" || name == "trunc" || name == "frac" || name == "sign" ||
        name == "wave" || name == "noise") {
        min_args = 1; max_args = 1; return true;
    }
    if (name == "pow" || name == "atan2" || name == "hypot" ||
        name == "mod" || name == "fmod" || name == "min" || name == "max" ||
        name == "step" || name == "pingpong") {
        min_args = 2; max_args = 2; return true;
    }
    if (name == "clamp" || name == "lerp" || name == "mix" || name == "smoothstep") {
        min_args = 3; max_args = 3; return true;
    }
    return false;
}

double hash1d(int n) {
    uint32_t x = static_cast<uint32_t>(n);
    x = (x << 13) ^ x;
    return 1.0 - static_cast<double>((x * (x * x * 15731u + 789221u) + 1376312589u) & 0x7fffffffu) / 1073741824.0;
}

double value_noise1d(double x) {
    int i = static_cast<int>(std::floor(x));
    double f = x - static_cast<double>(i);
    double u = f * f * (3.0 - 2.0 * f);
    double a = hash1d(i);
    double b = hash1d(i + 1);
    return a + (b - a) * u;
}

class Parser {
public:
    Parser(const std::vector<Token>& toks, std::vector<ExprNode>& nodes)
        : toks_(toks), nodes_(nodes) {}

    int parse(std::string& err) {
        int root = parse_ternary(err);
        if (root < 0) return -1;
        if (peek().kind != TokKind::End) {
            err = "位置 " + std::to_string(peek().pos) + ": 多余的符号 '" + peek().text + "'";
            return -1;
        }
        return root;
    }

private:
    const Token& peek() const { return toks_[pos_]; }
    const Token& advance() { return toks_[pos_++]; }
    bool match(TokKind k) {
        if (peek().kind == k) {
            ++pos_;
            return true;
        }
        return false;
    }

    int push(ExprNode node) {
        int idx = static_cast<int>(nodes_.size());
        nodes_.push_back(std::move(node));
        return idx;
    }

    int parse_ternary(std::string& err) {
        int cond = parse_or(err);
        if (cond < 0) return -1;
        if (match(TokKind::Question)) {
            int t_branch = parse_ternary(err);
            if (t_branch < 0) return -1;
            if (!match(TokKind::Colon)) {
                err = "位置 " + std::to_string(peek().pos) + ": 三元表达式缺少 ':'";
                return -1;
            }
            int f_branch = parse_ternary(err);
            if (f_branch < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::Ternary;
            n.a = cond;
            n.b = t_branch;
            n.c = f_branch;
            return push(std::move(n));
        }
        return cond;
    }

    int parse_or(std::string& err) {
        int lhs = parse_and(err);
        if (lhs < 0) return -1;
        while (match(TokKind::Or)) {
            int rhs = parse_and(err);
            if (rhs < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::Or;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_and(std::string& err) {
        int lhs = parse_equality(err);
        if (lhs < 0) return -1;
        while (match(TokKind::And)) {
            int rhs = parse_equality(err);
            if (rhs < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::And;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_equality(std::string& err) {
        int lhs = parse_comparison(err);
        if (lhs < 0) return -1;
        while (peek().kind == TokKind::Eq || peek().kind == TokKind::Ne) {
            TokKind op = advance().kind;
            int rhs = parse_comparison(err);
            if (rhs < 0) return -1;
            ExprNode n;
            n.kind = (op == TokKind::Eq) ? ExprNode::Kind::Eq : ExprNode::Kind::Ne;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_comparison(std::string& err) {
        int lhs = parse_additive(err);
        if (lhs < 0) return -1;
        while (peek().kind == TokKind::Lt || peek().kind == TokKind::Le ||
               peek().kind == TokKind::Gt || peek().kind == TokKind::Ge) {
            TokKind op = advance().kind;
            int rhs = parse_additive(err);
            if (rhs < 0) return -1;
            ExprNode n;
            if (op == TokKind::Lt) n.kind = ExprNode::Kind::Lt;
            else if (op == TokKind::Le) n.kind = ExprNode::Kind::Le;
            else if (op == TokKind::Gt) n.kind = ExprNode::Kind::Gt;
            else n.kind = ExprNode::Kind::Ge;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_additive(std::string& err) {
        int lhs = parse_multiplicative(err);
        if (lhs < 0) return -1;
        while (peek().kind == TokKind::Plus || peek().kind == TokKind::Minus) {
            TokKind op = advance().kind;
            int rhs = parse_multiplicative(err);
            if (rhs < 0) return -1;
            ExprNode n;
            n.kind = (op == TokKind::Plus) ? ExprNode::Kind::Add : ExprNode::Kind::Sub;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_multiplicative(std::string& err) {
        int lhs = parse_power(err);
        if (lhs < 0) return -1;
        while (peek().kind == TokKind::Star || peek().kind == TokKind::Slash || peek().kind == TokKind::Percent) {
            TokKind op = advance().kind;
            int rhs = parse_power(err);
            if (rhs < 0) return -1;
            ExprNode n;
            if (op == TokKind::Star) n.kind = ExprNode::Kind::Mul;
            else if (op == TokKind::Slash) n.kind = ExprNode::Kind::Div;
            else n.kind = ExprNode::Kind::Mod;
            n.a = lhs; n.b = rhs;
            lhs = push(std::move(n));
        }
        return lhs;
    }

    int parse_power(std::string& err) {
        int base = parse_unary(err);
        if (base < 0) return -1;
        if (match(TokKind::Caret)) {
            int exp = parse_power(err); // right-associative
            if (exp < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::Pow;
            n.a = base; n.b = exp;
            return push(std::move(n));
        }
        return base;
    }

    int parse_unary(std::string& err) {
        if (match(TokKind::Plus)) {
            return parse_unary(err);
        }
        if (match(TokKind::Minus)) {
            int sub = parse_unary(err);
            if (sub < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::UnaryNeg;
            n.a = sub;
            return push(std::move(n));
        }
        if (match(TokKind::Bang)) {
            int sub = parse_unary(err);
            if (sub < 0) return -1;
            ExprNode n;
            n.kind = ExprNode::Kind::UnaryNot;
            n.a = sub;
            return push(std::move(n));
        }
        return parse_primary(err);
    }

    int parse_primary(std::string& err) {
        const Token& t = peek();
        if (t.kind == TokKind::Number) {
            advance();
            ExprNode n;
            n.kind = ExprNode::Kind::Number;
            n.number = t.number;
            return push(std::move(n));
        }

        if (t.kind == TokKind::VarRef) {
            advance();
            ExprNode n;
            n.kind = ExprNode::Kind::Variable;
            n.text = t.text;
            return push(std::move(n));
        }

        if (t.kind == TokKind::Ident) {
            advance();
            std::string lower = to_lower(t.text);

            // Function call
            if (match(TokKind::LParen)) {
                int min_args = 0, max_args = 0;
                if (!is_known_func(lower, min_args, max_args)) {
                    err = "未知函数 '" + t.text + "'";
                    return -1;
                }
                std::vector<int> args;
                if (!match(TokKind::RParen)) {
                    while (true) {
                        int arg = parse_ternary(err);
                        if (arg < 0) return -1;
                        args.push_back(arg);
                        if (match(TokKind::Comma)) continue;
                        if (match(TokKind::RParen)) break;
                        err = "位置 " + std::to_string(peek().pos) + ": 函数 '" + t.text + "' 缺少 ')'";
                        return -1;
                    }
                }
                int count = static_cast<int>(args.size());
                if (count < min_args || count > max_args) {
                    err = "函数 '" + t.text + "' 参数个数错误 (需要 " + std::to_string(min_args) + " 个)";
                    return -1;
                }
                ExprNode n;
                n.kind = ExprNode::Kind::FuncCall;
                n.text = lower;
                n.args = std::move(args);
                return push(std::move(n));
            }

            // Mathematical constants
            if (lower == "pi") {
                ExprNode n; n.kind = ExprNode::Kind::Number; n.number = kPi;
                return push(std::move(n));
            }
            if (lower == "tau") {
                ExprNode n; n.kind = ExprNode::Kind::Number; n.number = kTau;
                return push(std::move(n));
            }
            if (lower == "e") {
                ExprNode n; n.kind = ExprNode::Kind::Number; n.number = kEulerE;
                return push(std::move(n));
            }

            err = "未知标识符 '" + t.text + "' (传感器/时间请使用 ${" + t.text + "} 语法)";
            return -1;
        }

        if (match(TokKind::LParen)) {
            int inner = parse_ternary(err);
            if (inner < 0) return -1;
            if (!match(TokKind::RParen)) {
                err = "位置 " + std::to_string(peek().pos) + ": 缺少闭合括号 ')'";
                return -1;
            }
            return inner;
        }

        err = "位置 " + std::to_string(t.pos) + ": 期望数值、${变量} 或表达式";
        return -1;
    }

    const std::vector<Token>& toks_;
    std::vector<ExprNode>& nodes_;
    size_t pos_ = 0;
};

} // namespace

bool CompiledExpr::compile(const std::string& source, std::string& out_error) {
    source_ = source;
    error_.clear();
    out_error.clear();
    nodes_.clear();
    root_ = -1;

    // Check if empty/whitespace
    bool all_ws = true;
    for (char c : source) {
        if (!std::isspace(static_cast<unsigned char>(c))) {
            all_ws = false;
            break;
        }
    }
    if (all_ws) {
        valid_ = true;
        return true;
    }

    std::vector<Token> toks;
    Lexer lexer(source);
    if (!lexer.tokenize(toks, error_)) {
        out_error = error_;
        valid_ = false;
        return false;
    }

    Parser parser(toks, nodes_);
    root_ = parser.parse(error_);
    if (root_ < 0) {
        out_error = error_;
        valid_ = false;
        return false;
    }

    valid_ = true;
    return true;
}

double CompiledExpr::eval(const ExprVars& vars, double fallback) const {
    if (!valid_ || root_ < 0) return fallback;
    double res = eval_node(root_, vars);
    if (!std::isfinite(res)) return fallback;
    return res;
}

double CompiledExpr::eval_node(int idx, const ExprVars& vars) const {
    const ExprNode& n = nodes_[idx];
    switch (n.kind) {
        case ExprNode::Kind::Number:
            return n.number;
        case ExprNode::Kind::Variable: {
            auto it = vars.find(n.text);
            return (it != vars.end()) ? it->second : 0.0;
        }
        case ExprNode::Kind::UnaryNeg:
            return -eval_node(n.a, vars);
        case ExprNode::Kind::UnaryNot:
            return (std::fabs(eval_node(n.a, vars)) < 1e-12) ? 1.0 : 0.0;
        case ExprNode::Kind::Add:
            return eval_node(n.a, vars) + eval_node(n.b, vars);
        case ExprNode::Kind::Sub:
            return eval_node(n.a, vars) - eval_node(n.b, vars);
        case ExprNode::Kind::Mul:
            return eval_node(n.a, vars) * eval_node(n.b, vars);
        case ExprNode::Kind::Div: {
            double d = eval_node(n.b, vars);
            return (std::fabs(d) < 1e-12) ? 0.0 : (eval_node(n.a, vars) / d);
        }
        case ExprNode::Kind::Mod: {
            double d = eval_node(n.b, vars);
            return (std::fabs(d) < 1e-12) ? 0.0 : std::fmod(eval_node(n.a, vars), d);
        }
        case ExprNode::Kind::Pow:
            return std::pow(eval_node(n.a, vars), eval_node(n.b, vars));
        case ExprNode::Kind::Lt:
            return eval_node(n.a, vars) < eval_node(n.b, vars) ? 1.0 : 0.0;
        case ExprNode::Kind::Le:
            return eval_node(n.a, vars) <= eval_node(n.b, vars) ? 1.0 : 0.0;
        case ExprNode::Kind::Gt:
            return eval_node(n.a, vars) > eval_node(n.b, vars) ? 1.0 : 0.0;
        case ExprNode::Kind::Ge:
            return eval_node(n.a, vars) >= eval_node(n.b, vars) ? 1.0 : 0.0;
        case ExprNode::Kind::Eq:
            return std::fabs(eval_node(n.a, vars) - eval_node(n.b, vars)) < 1e-9 ? 1.0 : 0.0;
        case ExprNode::Kind::Ne:
            return std::fabs(eval_node(n.a, vars) - eval_node(n.b, vars)) >= 1e-9 ? 1.0 : 0.0;
        case ExprNode::Kind::And:
            return (std::fabs(eval_node(n.a, vars)) > 1e-12 && std::fabs(eval_node(n.b, vars)) > 1e-12) ? 1.0 : 0.0;
        case ExprNode::Kind::Or:
            return (std::fabs(eval_node(n.a, vars)) > 1e-12 || std::fabs(eval_node(n.b, vars)) > 1e-12) ? 1.0 : 0.0;
        case ExprNode::Kind::Ternary:
            return (std::fabs(eval_node(n.a, vars)) > 1e-12) ? eval_node(n.b, vars) : eval_node(n.c, vars);
        case ExprNode::Kind::FuncCall: {
            const std::string& fn = n.text;
            double v0 = n.args.size() >= 1 ? eval_node(n.args[0], vars) : 0.0;
            double v1 = n.args.size() >= 2 ? eval_node(n.args[1], vars) : 0.0;
            double v2 = n.args.size() >= 3 ? eval_node(n.args[2], vars) : 0.0;

            if (fn == "sin") return std::sin(v0);
            if (fn == "cos") return std::cos(v0);
            if (fn == "tan") return std::tan(v0);
            if (fn == "asin") return std::asin(std::clamp(v0, -1.0, 1.0));
            if (fn == "acos") return std::acos(std::clamp(v0, -1.0, 1.0));
            if (fn == "atan") return std::atan(v0);
            if (fn == "atan2") return std::atan2(v0, v1);
            if (fn == "sinh") return std::sinh(v0);
            if (fn == "cosh") return std::cosh(v0);
            if (fn == "tanh") return std::tanh(v0);
            if (fn == "sind") return std::sin(v0 * kPi / 180.0);
            if (fn == "cosd") return std::cos(v0 * kPi / 180.0);
            if (fn == "tand") return std::tan(v0 * kPi / 180.0);
            if (fn == "rad" || fn == "deg2rad") return v0 * kPi / 180.0;
            if (fn == "deg" || fn == "rad2deg") return v0 * 180.0 / kPi;
            if (fn == "sqrt") return std::sqrt(std::max(0.0, v0));
            if (fn == "cbrt") return std::cbrt(v0);
            if (fn == "pow") return std::pow(v0, v1);
            if (fn == "exp") return std::exp(v0);
            if (fn == "log" || fn == "ln") return v0 > 0.0 ? std::log(v0) : 0.0;
            if (fn == "log10") return v0 > 0.0 ? std::log10(v0) : 0.0;
            if (fn == "log2") return v0 > 0.0 ? std::log2(v0) : 0.0;
            if (fn == "hypot") return std::hypot(v0, v1);
            if (fn == "abs" || fn == "fabs") return std::fabs(v0);
            if (fn == "floor") return std::floor(v0);
            if (fn == "ceil") return std::ceil(v0);
            if (fn == "round") return std::round(v0);
            if (fn == "trunc") return std::trunc(v0);
            if (fn == "frac") return v0 - std::floor(v0);
            if (fn == "sign") return (v0 > 0.0) ? 1.0 : (v0 < 0.0 ? -1.0 : 0.0);
            if (fn == "mod" || fn == "fmod") return (std::fabs(v1) < 1e-12) ? 0.0 : std::fmod(v0, v1);
            if (fn == "min") return std::min(v0, v1);
            if (fn == "max") return std::max(v0, v1);
            if (fn == "clamp") return std::clamp(v0, std::min(v1, v2), std::max(v1, v2));
            if (fn == "lerp" || fn == "mix") return v0 + (v1 - v0) * v2;
            if (fn == "step") return (v1 >= v0) ? 1.0 : 0.0;
            if (fn == "smoothstep") {
                double denom = (v1 - v0);
                double t = (std::fabs(denom) < 1e-12) ? 0.0 : std::clamp((v2 - v0) / denom, 0.0, 1.0);
                return t * t * (3.0 - 2.0 * t);
            }
            if (fn == "pingpong") {
                if (std::fabs(v1) < 1e-12) return 0.0;
                double m = std::fmod(std::fabs(v0), 2.0 * v1);
                return (m <= v1) ? m : (2.0 * v1 - m);
            }
            if (fn == "wave") return 0.5 + 0.5 * std::sin(v0);
            if (fn == "noise") return value_noise1d(v0);
            return 0.0;
        }
    }
    return 0.0;
}

const char* expr_supported_functions_help() {
    return "函数: sin/cos/tan/sind/cosd/atan2/sqrt/pow/abs/floor/ceil/round/min/max/clamp/lerp/smoothstep/pingpong/wave/noise | 常量: pi, tau, e | 三元: a>0?1:0";
}

} // namespace pollux
