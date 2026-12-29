#include "calc.h"

/* Recursive descent, one function per precedence level:
     expression := term (('+' | '-') term)*
     term       := factor (('*' | '/' | '%') factor)*
     factor     := '-' factor | '(' expression ')' | number              */

struct parser {
    const char *at;
    const char *error;
    int depth;
};

static int32_t expression(struct parser *p);

static void skip_spaces(struct parser *p)
{
    while (*p->at == ' ')
        ++p->at;
}

static int32_t number(struct parser *p)
{
    uint32_t value = 0;
    int digits = 0;
    if (p->at[0] == '0' && (p->at[1] == 'x' || p->at[1] == 'X')) {
        p->at += 2;
        for (;; ++p->at, ++digits) {
            char c = *p->at;
            if (c >= '0' && c <= '9') value = value * 16 + (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') value = value * 16 + (uint32_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') value = value * 16 + (uint32_t)(c - 'A' + 10);
            else break;
        }
    } else {
        for (; *p->at >= '0' && *p->at <= '9'; ++p->at, ++digits)
            value = value * 10 + (uint32_t)(*p->at - '0');
    }
    if (!digits && !p->error)
        p->error = "expected a number";
    return (int32_t)value;
}

static int32_t factor(struct parser *p)
{
    skip_spaces(p);
    if (p->error)
        return 0;
    if (++p->depth > 64) {
        p->error = "expression too deeply nested";
        return 0;
    }
    int32_t value;
    if (*p->at == '-') {
        ++p->at;
        value = (int32_t)(0u - (uint32_t)factor(p));
    } else if (*p->at == '+') {
        ++p->at;
        value = factor(p);
    } else if (*p->at == '(') {
        ++p->at;
        value = expression(p);
        skip_spaces(p);
        if (*p->at == ')')
            ++p->at;
        else if (!p->error)
            p->error = "missing ')'";
    } else {
        value = number(p);
    }
    --p->depth;
    return value;
}

static int32_t term(struct parser *p)
{
    int32_t value = factor(p);
    for (;;) {
        skip_spaces(p);
        char op = *p->at;
        if (op != '*' && op != '/' && op != '%')
            return value;
        ++p->at;
        int32_t right = factor(p);
        if (p->error)
            return 0;
        if (op == '*') {
            value = (int32_t)((uint32_t)value * (uint32_t)right);
        } else if (right == 0) {
            p->error = "division by zero";
            return 0;
        } else if (value == INT32_MIN && right == -1) {
            /* The one signed division that overflows (and faults on x86). */
            value = op == '/' ? INT32_MIN : 0;
        } else {
            value = op == '/' ? value / right : value % right;
        }
    }
}

static int32_t expression(struct parser *p)
{
    int32_t value = term(p);
    for (;;) {
        skip_spaces(p);
        char op = *p->at;
        if (op != '+' && op != '-')
            return value;
        ++p->at;
        uint32_t right = (uint32_t)term(p);
        value = (int32_t)(op == '+' ? (uint32_t)value + right : (uint32_t)value - right);
    }
}

int calc_evaluate(const char *text, int32_t *result, const char **error)
{
    struct parser p;
    p.at = text;
    p.error = 0;
    p.depth = 0;
    int32_t value = expression(&p);
    skip_spaces(&p);
    if (!p.error && *p.at)
        p.error = "unexpected character";
    if (p.error) {
        *error = p.error;
        return -1;
    }
    *result = value;
    return 0;
}
