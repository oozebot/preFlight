///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CalibrationExpr.hpp"

#include <fast_float.h>

#include <climits>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace Luminary
{

// One parsed expression: a tree of nodes stored in one array, where each child is referred to by its index
class CalibrationExpr
{
public:
    enum class Kind : unsigned char
    {
        Number,
        Name,
        Negate,
        Binary,
        Conditional,
        Call
    };
    enum class Op : unsigned char
    {
        None,
        Add,
        Subtract,
        Multiply,
        Divide,
        Equal,
        NotEqual,
        Less,
        LessEqual,
        Greater,
        GreaterEqual,
        Min,
        Max,
        Round,
        Floor,
        Ceil,
        Abs,
        Sqrt,
        Clamp
    };
    struct Node
    {
        Kind kind = Kind::Number;
        Op op = Op::None;
        double number = 0.;
        std::string name;
        // Children: a binary operator's two operands, a conditional's test and branches, a call's arguments, a
        // name's index; -1 where there is none
        int child[3] = {-1, -1, -1};
        int children = 0;
    };

    std::vector<Node> nodes;
    int root = -1;
};

namespace
{

// The caps of a recipe's expression, tested on the text before it is parsed
constexpr size_t EXPRESSION_MAX_BYTES = 256;
constexpr int EXPRESSION_MAX_DEPTH = 32;

using Kind = CalibrationExpr::Kind;
using Op = CalibrationExpr::Op;
using Node = CalibrationExpr::Node;

struct Function
{
    std::string_view name;
    Op op;
    int arguments;
};

// The eight functions an expression may call, and how many arguments each takes
constexpr Function FUNCTIONS[] = {{"min", Op::Min, 2},     {"max", Op::Max, 2},    {"round", Op::Round, 1},
                                  {"floor", Op::Floor, 1}, {"ceil", Op::Ceil, 1},  {"abs", Op::Abs, 1},
                                  {"sqrt", Op::Sqrt, 1},   {"clamp", Op::Clamp, 3}};

bool is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

bool is_name_start(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool is_name_char(char c)
{
    return is_name_start(c) || is_digit(c);
}

// The deepest nesting of round and square brackets, counted on the text alone; a closing bracket that closes
// nothing lowers nothing
int bracket_depth(std::string_view text)
{
    int depth = 0;
    int deepest = 0;
    for (const char c : text)
    {
        if (c == '(' || c == '[')
        {
            ++depth;
            if (depth > deepest)
                deepest = depth;
        }
        else if ((c == ')' || c == ']') && depth > 0)
            --depth;
    }
    return deepest;
}

// A recursive descent over the grammar, lowest precedence first: a ? b : c, which groups to the right; == and
// !=; < <= > >=; + and -; * and /; a leading minus or plus; then a number, a name with or without an index, a
// call of one of the eight functions, or a bracketed expression. The first fault ends the parse with its keyword.
class Parser
{
public:
    Parser(std::string_view text, CalibrationExpr &expr, std::vector<CalibrationExprName> &names)
        : m_text(text), m_expr(expr), m_names(names)
    {
    }

    // The root node, or -1 with the keyword set
    int parse()
    {
        const int root = conditional();
        if (root < 0)
            return -1;
        skip_space();
        if (m_at != m_text.size())
            return fail("syntax");
        return root;
    }

    const std::string &error() const { return m_error; }

private:
    int fail(const char *keyword)
    {
        if (m_error.empty())
            m_error = keyword;
        return -1;
    }

    void skip_space()
    {
        while (m_at < m_text.size() && is_space(m_text[m_at]))
            ++m_at;
    }

    // The next byte after any space, or 0 at the end of the text
    char peek()
    {
        skip_space();
        return m_at < m_text.size() ? m_text[m_at] : char(0);
    }

    char peek_second() const { return m_at + 1 < m_text.size() ? m_text[m_at + 1] : char(0); }

    // Moves past a run of digits and returns its length
    size_t skip_digits()
    {
        const size_t begin = m_at;
        while (m_at < m_text.size() && is_digit(m_text[m_at]))
            ++m_at;
        return m_at - begin;
    }

    int add(Node node)
    {
        m_expr.nodes.push_back(std::move(node));
        return int(m_expr.nodes.size()) - 1;
    }

    int binary(Op op, int left, int right)
    {
        Node node;
        node.kind = Kind::Binary;
        node.op = op;
        node.child[0] = left;
        node.child[1] = right;
        node.children = 2;
        return add(std::move(node));
    }

    int conditional()
    {
        const int test = equality();
        if (test < 0)
            return -1;
        if (peek() != '?')
            return test;
        ++m_at;
        const int taken = conditional();
        if (taken < 0)
            return -1;
        if (peek() != ':')
            return fail("syntax");
        ++m_at;
        const int other = conditional();
        if (other < 0)
            return -1;
        Node node;
        node.kind = Kind::Conditional;
        node.child[0] = test;
        node.child[1] = taken;
        node.child[2] = other;
        node.children = 3;
        return add(std::move(node));
    }

    int equality()
    {
        int left = relational();
        while (left >= 0)
        {
            const char c = peek();
            Op op = Op::None;
            if (c == '=' && peek_second() == '=')
                op = Op::Equal;
            else if (c == '!' && peek_second() == '=')
                op = Op::NotEqual;
            else
                break;
            m_at += 2;
            const int right = relational();
            if (right < 0)
                return -1;
            left = binary(op, left, right);
        }
        return left;
    }

    int relational()
    {
        int left = additive();
        while (left >= 0)
        {
            const char c = peek();
            if (c != '<' && c != '>')
                break;
            const bool or_equal = peek_second() == '=';
            const Op op = c == '<' ? (or_equal ? Op::LessEqual : Op::Less)
                                   : (or_equal ? Op::GreaterEqual : Op::Greater);
            m_at += or_equal ? 2 : 1;
            const int right = additive();
            if (right < 0)
                return -1;
            left = binary(op, left, right);
        }
        return left;
    }

    int additive()
    {
        int left = multiplicative();
        while (left >= 0)
        {
            const char c = peek();
            if (c != '+' && c != '-')
                break;
            ++m_at;
            const int right = multiplicative();
            if (right < 0)
                return -1;
            left = binary(c == '+' ? Op::Add : Op::Subtract, left, right);
        }
        return left;
    }

    int multiplicative()
    {
        int left = unary();
        while (left >= 0)
        {
            const char c = peek();
            if (c != '*' && c != '/')
                break;
            ++m_at;
            const int right = unary();
            if (right < 0)
                return -1;
            left = binary(c == '*' ? Op::Multiply : Op::Divide, left, right);
        }
        return left;
    }

    int unary()
    {
        const char c = peek();
        if (c == '+')
        {
            ++m_at;
            return unary();
        }
        if (c == '-')
        {
            ++m_at;
            const int operand = unary();
            if (operand < 0)
                return -1;
            Node node;
            node.kind = Kind::Negate;
            node.child[0] = operand;
            node.children = 1;
            return add(std::move(node));
        }
        return primary();
    }

    int primary()
    {
        const char c = peek();
        if (c == '(')
        {
            ++m_at;
            const int inner = conditional();
            if (inner < 0)
                return -1;
            if (peek() != ')')
                return fail("syntax");
            ++m_at;
            return inner;
        }
        if (is_digit(c) || c == '.')
            return number();
        if (is_name_start(c))
            return name();
        return fail("syntax");
    }

    // Digits, an optional fraction and an optional exponent, read in the C locale; a name may not follow it
    int number()
    {
        const size_t begin = m_at;
        const size_t whole = skip_digits();
        size_t fraction = 0;
        if (m_at < m_text.size() && m_text[m_at] == '.')
        {
            ++m_at;
            fraction = skip_digits();
        }
        if (whole + fraction == 0)
            return fail("syntax");
        if (m_at < m_text.size() && (m_text[m_at] == 'e' || m_text[m_at] == 'E'))
        {
            size_t exponent = m_at + 1;
            if (exponent < m_text.size() && (m_text[exponent] == '+' || m_text[exponent] == '-'))
                ++exponent;
            if (exponent < m_text.size() && is_digit(m_text[exponent]))
            {
                m_at = exponent;
                skip_digits();
            }
        }
        if (m_at < m_text.size() && is_name_char(m_text[m_at]))
            return fail("syntax");

        Node node;
        node.kind = Kind::Number;
        const char *first = m_text.data() + begin;
        const char *last = m_text.data() + m_at;
        const auto read = fast_float::from_chars(first, last, node.number);
        // A literal outside the range of a double has no value, which its evaluation reports
        if (read.ec != std::errc() || read.ptr != last)
            node.number = std::numeric_limits<double>::quiet_NaN();
        return add(std::move(node));
    }

    int name()
    {
        const size_t begin = m_at;
        while (m_at < m_text.size() && is_name_char(m_text[m_at]))
            ++m_at;
        std::string word(m_text.substr(begin, m_at - begin));

        const char next = peek();
        if (next == '(')
            return call(word);

        const bool indexed = next == '[';
        note(word, indexed);
        Node node;
        node.kind = Kind::Name;
        node.name = std::move(word);
        if (indexed)
        {
            ++m_at;
            const int index = conditional();
            if (index < 0)
                return -1;
            if (peek() != ']')
                return fail("syntax");
            ++m_at;
            node.child[0] = index;
            node.children = 1;
        }
        return add(std::move(node));
    }

    // A function is never one of the names the text reads
    int call(const std::string &word)
    {
        const Function *function = nullptr;
        for (const Function &candidate : FUNCTIONS)
            if (candidate.name == word)
                function = &candidate;
        if (function == nullptr)
            return fail("function");

        ++m_at; // the opening bracket
        std::vector<int> arguments;
        if (peek() == ')')
            ++m_at;
        else
            for (;;)
            {
                const int argument = conditional();
                if (argument < 0)
                    return -1;
                arguments.push_back(argument);
                const char c = peek();
                if (c == ',')
                {
                    ++m_at;
                    continue;
                }
                if (c == ')')
                {
                    ++m_at;
                    break;
                }
                return fail("syntax");
            }
        if (int(arguments.size()) != function->arguments)
            return fail("arguments");

        Node node;
        node.kind = Kind::Call;
        node.op = function->op;
        for (size_t i = 0; i < arguments.size(); ++i)
            node.child[i] = arguments[i];
        node.children = int(arguments.size());
        return add(std::move(node));
    }

    // Each name once per name and form, in the order the text first reads it
    void note(const std::string &word, bool indexed)
    {
        for (const CalibrationExprName &known : m_names)
            if (known.name == word && known.indexed == indexed)
                return;
        m_names.push_back({word, indexed});
    }

    std::string_view m_text;
    size_t m_at = 0;
    CalibrationExpr &m_expr;
    std::vector<CalibrationExprName> &m_names;
    std::string m_error;
};

// Evaluates a node. Every value on the way must be finite, because a comparison with a NaN would return 0 or 1 and
// pass as a value.
class Evaluator
{
public:
    Evaluator(const CalibrationExpr &expr, const CalibrationExprLookup &lookup) : m_expr(expr), m_lookup(lookup) {}

    std::optional<double> value(int index) const
    {
        if (index < 0 || size_t(index) >= m_expr.nodes.size())
            return std::nullopt;
        const std::optional<double> result = compute(m_expr.nodes[size_t(index)]);
        if (!result || !std::isfinite(*result))
            return std::nullopt;
        return result;
    }

private:
    std::optional<double> compute(const Node &node) const
    {
        switch (node.kind)
        {
        case Kind::Number:
            return node.number;
        case Kind::Name:
            return name(node);
        case Kind::Negate:
        {
            const std::optional<double> operand = value(node.child[0]);
            if (!operand)
                return std::nullopt;
            return -*operand;
        }
        case Kind::Binary:
            return binary(node);
        case Kind::Conditional:
        {
            // Only the branch taken is evaluated, so the other may divide by zero
            const std::optional<double> test = value(node.child[0]);
            if (!test)
                return std::nullopt;
            return value(*test != 0. ? node.child[1] : node.child[2]);
        }
        case Kind::Call:
            return call(node);
        }
        return std::nullopt;
    }

    std::optional<double> name(const Node &node) const
    {
        int index = -1;
        if (node.children == 1)
        {
            // An index is a whole number from 0
            const std::optional<double> at = value(node.child[0]);
            if (!at || *at < 0. || *at > double(INT_MAX) || std::floor(*at) != *at)
                return std::nullopt;
            index = int(*at);
        }
        if (!m_lookup)
            return std::nullopt;
        return m_lookup(node.name, index);
    }

    std::optional<double> binary(const Node &node) const
    {
        const std::optional<double> left = value(node.child[0]);
        if (!left)
            return std::nullopt;
        const std::optional<double> right = value(node.child[1]);
        if (!right)
            return std::nullopt;
        const double a = *left;
        const double b = *right;
        switch (node.op)
        {
        case Op::Add:
            return a + b;
        case Op::Subtract:
            return a - b;
        case Op::Multiply:
            return a * b;
        case Op::Divide:
            return a / b;
        case Op::Equal:
            return a == b ? 1. : 0.;
        case Op::NotEqual:
            return a != b ? 1. : 0.;
        case Op::Less:
            return a < b ? 1. : 0.;
        case Op::LessEqual:
            return a <= b ? 1. : 0.;
        case Op::Greater:
            return a > b ? 1. : 0.;
        case Op::GreaterEqual:
            return a >= b ? 1. : 0.;
        default:
            return std::nullopt;
        }
    }

    std::optional<double> call(const Node &node) const
    {
        double arguments[3] = {0., 0., 0.};
        for (int i = 0; i < node.children; ++i)
        {
            const std::optional<double> argument = value(node.child[i]);
            if (!argument)
                return std::nullopt;
            arguments[i] = *argument;
        }
        const double x = arguments[0];
        switch (node.op)
        {
        case Op::Min:
            return arguments[1] < x ? arguments[1] : x;
        case Op::Max:
            return arguments[1] > x ? arguments[1] : x;
        case Op::Round:
            // To the nearest whole number, a half away from zero
            return std::round(x);
        case Op::Floor:
            return std::floor(x);
        case Op::Ceil:
            return std::ceil(x);
        case Op::Abs:
            return std::abs(x);
        case Op::Sqrt:
            return std::sqrt(x);
        case Op::Clamp:
        {
            const double raised = x < arguments[1] ? arguments[1] : x;
            return raised > arguments[2] ? arguments[2] : raised;
        }
        default:
            return std::nullopt;
        }
    }

    const CalibrationExpr &m_expr;
    const CalibrationExprLookup &m_lookup;
};

} // namespace

CalibrationExprParsed parse_calibration_expr(std::string_view text)
{
    CalibrationExprParsed parsed;
    // The length, then the depth, both on the text, so that the parser's own recursion decides no outcome
    if (text.size() > EXPRESSION_MAX_BYTES)
    {
        parsed.error = "too_long";
        return parsed;
    }
    if (bracket_depth(text) > EXPRESSION_MAX_DEPTH)
    {
        parsed.error = "too_deep";
        return parsed;
    }

    auto expr = std::make_shared<CalibrationExpr>();
    std::vector<CalibrationExprName> names;
    Parser parser(text, *expr, names);
    const int root = parser.parse();
    if (root < 0)
    {
        parsed.error = parser.error().empty() ? std::string("syntax") : parser.error();
        return parsed;
    }
    expr->root = root;
    parsed.expr = std::move(expr);
    parsed.names = std::move(names);
    return parsed;
}

std::optional<double> evaluate_calibration_expr(const CalibrationExpr &expr, const CalibrationExprLookup &lookup)
{
    return Evaluator(expr, lookup).value(expr.root);
}

} // namespace Luminary
