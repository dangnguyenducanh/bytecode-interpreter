"""On-demand lexer for Tarn (reference implementation).

Purpose: turn source text into tokens one at a time. The parser keeps exactly
one token of lookahead (D9), so a lexical error is reported when the offending
token becomes the parser's *current* token, at the same point in the token
stream as in the C lexer.

Invariants:
  * The source is a str of code points 0..255 (the file is read as latin-1, D7),
    so every character is one byte.
  * `next_token` never reads past the end; a NUL byte inside the source is an
    ordinary unexpected byte, not the end of input (the C lexer uses an explicit
    end pointer for the same reason).
  * Lexer errors raise SyntaxErr with `where=None`, printed as
    `[line N] syntax error: message`.
"""

KEYWORDS = frozenset(
    "let fn rec if else while for in match return break continue and or not true false nil".split()
)

# Token types: the lexeme itself for keywords and punctuation, plus these three.
IDENT, NUMBER, STRING, EOF = "IDENT", "NUMBER", "STRING", "EOF"


class SyntaxErr(Exception):
    """First syntax error. `where` is None (lexer error), 'end' or a lexeme."""

    def __init__(self, line, where, message):
        super().__init__(message)
        self.line = line
        self.where = where
        self.message = message

    def format(self):
        if self.where is None:
            return "[line %d] syntax error: %s" % (self.line, self.message)
        if self.where == "end":
            return "[line %d] syntax error at end: %s" % (self.line, self.message)
        return "[line %d] syntax error at '%s': %s" % (self.line, self.where, self.message)


class Token:
    __slots__ = ("type", "lexeme", "line", "value")

    def __init__(self, type_, lexeme, line, value=None):
        self.type = type_
        self.lexeme = lexeme
        self.line = line
        self.value = value  # float for NUMBER, decoded str for STRING

    def __repr__(self):
        return "Token(%s %r line %d)" % (self.type, self.lexeme, self.line)


def _is_alpha(c):
    return ("a" <= c <= "z") or ("A" <= c <= "Z") or c == "_"


def _is_digit(c):
    return "0" <= c <= "9"


def _printable(c):
    return " " <= c <= "~"


def _describe_byte(c):
    return "'%s'" % c if _printable(c) else "byte 0x%02X" % ord(c)


_SINGLE = {
    "(": "(", ")": ")", "{": "{", "}": "}", "[": "[", "]": "]",
    ",": ",", ";": ";", "+": "+", "-": "-", "*": "*", "/": "/", "%": "%",
}
_ESCAPES = {"n": "\n", "t": "\t", "r": "\r", "0": "\0", "\\": "\\", '"': '"'}
_HEX = "0123456789abcdefABCDEF"


class Lexer:
    def __init__(self, src):
        self.src = src
        self.pos = 0
        self.line = 1

    def _error(self, message):
        raise SyntaxErr(self.line, None, message)

    def _skip_space(self):
        src, n = self.src, len(self.src)
        while self.pos < n:
            c = src[self.pos]
            if c == "\n":
                self.line += 1
                self.pos += 1
            elif c in " \t\r":
                self.pos += 1
            elif c == "#":
                while self.pos < n and src[self.pos] != "\n":
                    self.pos += 1
            else:
                return

    def next_token(self):
        self._skip_space()
        src, n = self.src, len(self.src)
        start = self.pos
        if start >= n:
            return Token(EOF, "", self.line)
        c = src[start]
        if _is_alpha(c):
            p = start + 1
            while p < n and (_is_alpha(src[p]) or _is_digit(src[p])):
                p += 1
            self.pos = p
            word = src[start:p]
            return Token(word if word in KEYWORDS else IDENT, word, self.line)
        if _is_digit(c):
            return self._number(start)
        if c == '"':
            return self._string(start)
        self.pos = start + 1
        if c in _SINGLE:
            return Token(c, c, self.line)
        nxt = src[start + 1] if start + 1 < n else ""
        if c == ".":
            if nxt == ".":
                self.pos += 1
                return Token("..", "..", self.line)
            return Token(".", ".", self.line)
        if c == "=":
            if nxt == "=":
                self.pos += 1
                return Token("==", "==", self.line)
            if nxt == ">":
                self.pos += 1
                return Token("=>", "=>", self.line)
            return Token("=", "=", self.line)
        if c == "!" and nxt == "=":
            self.pos += 1
            return Token("!=", "!=", self.line)
        if c == "<" or c == ">":
            if nxt == "=":
                self.pos += 1
                return Token(c + "=", c + "=", self.line)
            return Token(c, c, self.line)
        if _printable(c):
            self._error("unexpected character '%s'" % c)
        self._error("unexpected byte 0x%02X" % ord(c))

    def _number(self, start):
        src, n = self.src, len(self.src)
        p = start
        while p < n and _is_digit(src[p]):
            p += 1
        # A '.' belongs to the number only if a digit follows, so 0..10 is 0 .. 10.
        if p + 1 < n and src[p] == "." and _is_digit(src[p + 1]):
            p += 1
            while p < n and _is_digit(src[p]):
                p += 1
        # An exponent counts only if it has digits; otherwise the 'e' is left over
        # and trips the malformed-number check below.
        if p < n and src[p] in "eE":
            q = p + 1
            if q < n and src[q] in "+-":
                q += 1
            if q < n and _is_digit(src[q]):
                while q < n and _is_digit(src[q]):
                    q += 1
                p = q
        if p < n and (_is_alpha(src[p]) or _is_digit(src[p])):
            self.pos = p
            self._error("malformed number")
        self.pos = p
        text = src[start:p]
        return Token(NUMBER, text, self.line, float(text))

    def _string(self, start):
        src, n = self.src, len(self.src)
        p = start + 1
        out = []
        while True:
            if p >= n or src[p] == "\n":
                self.pos = p
                self._error("unterminated string")
            c = src[p]
            if c == '"':
                p += 1
                break
            if c == "\\":
                p += 1
                if p >= n or src[p] == "\n":
                    self.pos = p
                    self._error("unterminated string")
                e = src[p]
                if e in _ESCAPES:
                    out.append(_ESCAPES[e])
                    p += 1
                elif e == "x":
                    if p + 2 < n and src[p + 1] in _HEX and src[p + 2] in _HEX:
                        out.append(chr(int(src[p + 1 : p + 3], 16)))
                        p += 3
                    else:
                        self.pos = p
                        self._error("invalid escape '\\x'")
                else:
                    self.pos = p
                    if _printable(e):
                        self._error("invalid escape '\\%s'" % e)
                    self._error("invalid escape byte 0x%02X" % ord(e))
            else:
                out.append(c)
                p += 1
        self.pos = p
        return Token(STRING, src[start:p], self.line, "".join(out))
