/* lexer.c: on-demand scanner, a line-for-line twin of ref/tarn_ref/lexer.py.
 *
 * Every rule here (when a '.' joins a number, when an exponent counts, which
 * escape error is raised first) is copied from the reference so that the first
 * lexical error of any byte string is the same in both. Error messages are
 * written into lx->errbuf; their texts are fixed by docs/ERRORS.md.
 */
#include "lexer.h"

#include <stdio.h>
#include <string.h>

void lexer_init(Lexer* lx, const char* source, size_t length) {
  lx->start = source;
  lx->current = source;
  lx->end = source + length;
  lx->line = 1;
}

static bool is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool is_digit(char c) { return c >= '0' && c <= '9'; }
static bool is_hex(char c) { return is_digit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
static bool printable(char c) { return c >= ' ' && c <= '~'; }

static Token make(Lexer* lx, TokenType t) {
  Token tok = {t, lx->start, (size_t)(lx->current - lx->start), lx->line};
  return tok;
}

static Token error_token(Lexer* lx, const char* fmt, int arg) {
  snprintf(lx->errbuf, sizeof lx->errbuf, fmt, arg);
  Token tok = {T_ERROR, lx->errbuf, strlen(lx->errbuf), lx->line};
  return tok;
}

static void skip_space(Lexer* lx) {
  while (lx->current < lx->end) {
    char c = *lx->current;
    if (c == '\n') {
      lx->line++;
      lx->current++;
    } else if (c == ' ' || c == '\t' || c == '\r') {
      lx->current++;
    } else if (c == '#') {
      while (lx->current < lx->end && *lx->current != '\n') lx->current++;
    } else {
      return;
    }
  }
}

static TokenType keyword_type(const char* s, size_t n) {
  static const struct {
    const char* word;
    TokenType type;
  } kw[] = {{"let", T_LET},     {"fn", T_FN},       {"rec", T_REC},     {"if", T_IF},     {"else", T_ELSE},
            {"while", T_WHILE}, {"for", T_FOR},     {"in", T_IN},       {"match", T_MATCH}, {"return", T_RETURN},
            {"break", T_BREAK}, {"continue", T_CONTINUE}, {"and", T_AND}, {"or", T_OR},   {"not", T_NOT},
            {"true", T_TRUE},   {"false", T_FALSE}, {"nil", T_NIL}};
  for (size_t i = 0; i < sizeof kw / sizeof kw[0]; i++)
    if (strlen(kw[i].word) == n && memcmp(kw[i].word, s, n) == 0) return kw[i].type;
  return T_IDENT;
}

static Token number(Lexer* lx) {
  const char* p = lx->current; /* first digit */
  const char* end = lx->end;
  while (p < end && is_digit(*p)) p++;
  /* A '.' belongs to the number only if a digit follows, so 0..10 is 0 .. 10. */
  if (p + 1 < end && *p == '.' && is_digit(p[1])) {
    p++;
    while (p < end && is_digit(*p)) p++;
  }
  /* An exponent counts only if it has digits; otherwise the 'e' trips the check below. */
  if (p < end && (*p == 'e' || *p == 'E')) {
    const char* q = p + 1;
    if (q < end && (*q == '+' || *q == '-')) q++;
    if (q < end && is_digit(*q)) {
      while (q < end && is_digit(*q)) q++;
      p = q;
    }
  }
  lx->current = p;
  if (p < end && (is_alpha(*p) || is_digit(*p))) return error_token(lx, "malformed number", 0);
  return make(lx, T_NUMBER);
}

static Token string(Lexer* lx) {
  const char* p = lx->current + 1; /* after the opening quote */
  const char* end = lx->end;
  for (;;) {
    if (p >= end || *p == '\n') {
      lx->current = p;
      return error_token(lx, "unterminated string", 0);
    }
    char c = *p;
    if (c == '"') {
      p++;
      break;
    }
    if (c == '\\') {
      p++;
      if (p >= end || *p == '\n') {
        lx->current = p;
        return error_token(lx, "unterminated string", 0);
      }
      char e = *p;
      if (e == 'n' || e == 't' || e == 'r' || e == '0' || e == '\\' || e == '"') {
        p++;
      } else if (e == 'x') {
        if (p + 2 < end && is_hex(p[1]) && is_hex(p[2])) {
          p += 3;
        } else {
          lx->current = p;
          return error_token(lx, "invalid escape '\\x'", 0);
        }
      } else {
        lx->current = p;
        if (printable(e)) return error_token(lx, "invalid escape '\\%c'", e);
        return error_token(lx, "invalid escape byte 0x%02X", (unsigned char)e);
      }
    } else {
      p++;
    }
  }
  lx->current = p;
  return make(lx, T_STRING);
}

Token scan_token(Lexer* lx) {
  skip_space(lx);
  lx->start = lx->current;
  if (lx->current >= lx->end) return make(lx, T_EOF);
  char c = *lx->current;
  if (is_alpha(c)) {
    const char* p = lx->current + 1;
    while (p < lx->end && (is_alpha(*p) || is_digit(*p))) p++;
    lx->current = p;
    return make(lx, keyword_type(lx->start, (size_t)(p - lx->start)));
  }
  if (is_digit(c)) return number(lx);
  if (c == '"') return string(lx);
  lx->current++;
  char next = lx->current < lx->end ? *lx->current : '\0';
  bool has_next = lx->current < lx->end;
  switch (c) {
    case '(': return make(lx, T_LPAREN);
    case ')': return make(lx, T_RPAREN);
    case '{': return make(lx, T_LBRACE);
    case '}': return make(lx, T_RBRACE);
    case '[': return make(lx, T_LBRACKET);
    case ']': return make(lx, T_RBRACKET);
    case ',': return make(lx, T_COMMA);
    case ';': return make(lx, T_SEMI);
    case '+': return make(lx, T_PLUS);
    case '-': return make(lx, T_MINUS);
    case '*': return make(lx, T_STAR);
    case '/': return make(lx, T_SLASH);
    case '%': return make(lx, T_PERCENT);
    case '.':
      if (has_next && next == '.') {
        lx->current++;
        return make(lx, T_DOTDOT);
      }
      return make(lx, T_DOT);
    case '=':
      if (has_next && next == '=') {
        lx->current++;
        return make(lx, T_EQ);
      }
      if (has_next && next == '>') {
        lx->current++;
        return make(lx, T_ARROW);
      }
      return make(lx, T_ASSIGN);
    case '!':
      if (has_next && next == '=') {
        lx->current++;
        return make(lx, T_NE);
      }
      break;
    case '<':
    case '>':
      if (has_next && next == '=') {
        lx->current++;
        return make(lx, c == '<' ? T_LE : T_GE);
      }
      return make(lx, c == '<' ? T_LT : T_GT);
    default: break;
  }
  if (printable(c)) return error_token(lx, "unexpected character '%c'", c);
  return error_token(lx, "unexpected byte 0x%02X", (unsigned char)c);
}
