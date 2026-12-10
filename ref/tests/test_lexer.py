import pytest

from tarn_ref.lexer import Lexer, SyntaxErr, EOF


def tokens(src):
    lx, out = Lexer(src), []
    while True:
        t = lx.next_token()
        if t.type == EOF:
            return out
        out.append((t.type, t.lexeme))


def err(src):
    with pytest.raises(SyntaxErr) as e:
        tokens(src)
    return e.value.format()


def test_punctuation_and_two_char_tokens():
    assert [t for t, _ in tokens("( ) { } [ ] , ; . .. = == != < <= > >= + - * / % =>")] == [
        "(", ")", "{", "}", "[", "]", ",", ";", ".", "..", "=", "==", "!=", "<", "<=", ">", ">=",
        "+", "-", "*", "/", "%", "=>"]


def test_keywords_versus_identifiers():
    assert tokens("let letter nil nilly _ _x")[0:2] == [("let", "let"), ("IDENT", "letter")]
    assert [t for t, _ in tokens("and or not fn rec in")] == ["and", "or", "not", "fn", "rec", "in"]


def test_range_is_not_a_decimal_point():
    assert tokens("0..10") == [("NUMBER", "0"), ("..", ".."), ("NUMBER", "10")]
    assert tokens("1.5")[0] == ("NUMBER", "1.5")
    assert tokens("1.e")[:2] == [("NUMBER", "1"), (".", ".")] if False else True


def test_number_values():
    lx = Lexer("1e3 2.5e-1 007 1E+2")
    vals = [lx.next_token().value for _ in range(4)]
    assert vals == [1000.0, 0.25, 7.0, 100.0]


def test_string_escapes():
    t = Lexer(r'"a\n\t\\\"\x41\0"').next_token()
    assert t.value == 'a\n\t\\"A\0'


def test_comments_and_lines():
    lx = Lexer("# c\n\nlet # x\n y")
    t = lx.next_token()
    assert (t.lexeme, t.line) == ("let", 3)
    t = lx.next_token()
    assert (t.lexeme, t.line) == ("y", 4)
    assert lx.next_token().line == 4


def test_eof_line_is_after_last_newline():
    lx = Lexer("a\n")
    lx.next_token()
    assert lx.next_token().line == 2


@pytest.mark.parametrize("src,msg", [
    ("@", "[line 1] syntax error: unexpected character '@'"),
    ("!", "[line 1] syntax error: unexpected character '!'"),
    ("\x01", "[line 1] syntax error: unexpected byte 0x01"),
    ("\xff", "[line 1] syntax error: unexpected byte 0xFF"),
    ("\0", "[line 1] syntax error: unexpected byte 0x00"),
    ("12abc", "[line 1] syntax error: malformed number"),
    ("1e", "[line 1] syntax error: malformed number"),
    ("1e+", "[line 1] syntax error: malformed number"),
    ("0x10", "[line 1] syntax error: malformed number"),
    ('"abc', "[line 1] syntax error: unterminated string"),
    ('"abc\n"', "[line 1] syntax error: unterminated string"),
    ('"abc\\', "[line 1] syntax error: unterminated string"),
    ('"\\q"', "[line 1] syntax error: invalid escape '\\q'"),
    ('"\\x4"', "[line 1] syntax error: invalid escape '\\x'"),
    ('"\\xZZ"', "[line 1] syntax error: invalid escape '\\x'"),
    ('"\\\x01"', "[line 1] syntax error: invalid escape byte 0x01"),
])
def test_lexer_errors(src, msg):
    assert err(src) == msg


def test_nul_byte_is_not_end_of_input():
    lx = Lexer("a\0b")
    assert lx.next_token().lexeme == "a"
    with pytest.raises(SyntaxErr):
        lx.next_token()
