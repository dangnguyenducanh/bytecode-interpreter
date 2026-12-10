/* lexer.h: on-demand scanner over a byte range.
 *
 * scan_token returns one token per call and never allocates. The source is
 * [start, end): a NUL byte is an ordinary (unexpected) byte, so the scanner
 * always compares against `end`, never against a terminator. A lexical error
 * is returned as TOKEN_ERROR whose lexeme is the message (kept in the lexer's
 * own buffer, valid until the next scan_token call).
 */
#ifndef TARN_LEXER_H
#define TARN_LEXER_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
  /* single-character and multi-character punctuation */
  T_LPAREN, T_RPAREN, T_LBRACE, T_RBRACE, T_LBRACKET, T_RBRACKET,
  T_COMMA, T_SEMI, T_DOT, T_DOTDOT,
  T_PLUS, T_MINUS, T_STAR, T_SLASH, T_PERCENT,
  T_ASSIGN, T_EQ, T_NE, T_LT, T_LE, T_GT, T_GE, T_ARROW,
  /* literals */
  T_IDENT, T_NUMBER, T_STRING,
  /* keywords */
  T_LET, T_FN, T_REC, T_IF, T_ELSE, T_WHILE, T_FOR, T_IN, T_MATCH, T_RETURN,
  T_BREAK, T_CONTINUE, T_AND, T_OR, T_NOT, T_TRUE, T_FALSE, T_NIL,
  T_EOF, T_ERROR,
  T_COUNT
} TokenType;

typedef struct {
  TokenType type;
  const char* start;
  size_t length;
  int line;
} Token;

typedef struct {
  const char* start;   /* start of the current token */
  const char* current; /* next unread byte */
  const char* end;
  int line;
  char errbuf[64];
} Lexer;

void lexer_init(Lexer* lx, const char* source, size_t length);
Token scan_token(Lexer* lx);

#endif
