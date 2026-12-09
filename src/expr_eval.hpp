#pragma once

#include <string>
#include <unordered_map>
#include <vector>

namespace pollux {

using ExprVars = std::unordered_map<std::string, double>;

struct ExprNode {
    enum class Kind {
        Number,
        Variable,
        UnaryNeg,
        UnaryNot,
        Add,
        Sub,
        Mul,
        Div,
        Mod,
        Pow,
        Lt,
        Le,
        Gt,
        Ge,
        Eq,
        Ne,
        And,
        Or,
        Ternary,
        FuncCall
    };

    Kind kind = Kind::Number;
    double number = 0.0;
    std::string text; // variable name or function name
    int a = -1;
    int b = -1;
    int c = -1;
    std::vector<int> args;
};

class CompiledExpr {
public:
    bool compile(const std::string& source, std::string& out_error);
    double eval(const ExprVars& vars, double fallback = 0.0) const;

    bool empty() const { return root_ < 0; }
    bool valid() const { return valid_; }
    const std::string& source() const { return source_; }
    const std::string& error() const { return error_; }

private:
    double eval_node(int idx, const ExprVars& vars) const;

    std::string source_;
    std::string error_;
    std::vector<ExprNode> nodes_;
    int root_ = -1;
    bool valid_ = true;
};

// Returns a concise reference string of supported functions for UI help
const char* expr_supported_functions_help();

} // namespace pollux
