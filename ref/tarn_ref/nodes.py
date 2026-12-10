"""AST node classes of the reference interpreter.

Names are already resolved by the parser: a variable use is either `Local`
(hops, index) into the chain of runtime scopes, or `Global` (by name). `line`
is the line of the token that introduces the operation (SPEC D19).
"""


def _node(name, fields):
    names = tuple(fields.split())

    def __init__(self, *args):
        for n, a in zip(names, args):
            setattr(self, n, a)

    def __repr__(self):
        return "%s(%s)" % (name, ", ".join("%s=%r" % (n, getattr(self, n)) for n in names))

    return type(name, (), {"__slots__": names, "__init__": __init__, "__repr__": __repr__})


class Scope:
    """Compile-time scope; at run time every Scope is one Env of `nslots` slots."""

    __slots__ = ("names", "pending", "nslots")

    def __init__(self):
        self.names = []
        self.pending = []
        self.nslots = 0


# expressions
Lit = _node("Lit", "value")
ListLit = _node("ListLit", "items")
Local = _node("Local", "hops index line")
Global = _node("Global", "name line")
SetLocal = _node("SetLocal", "hops index value line")
SetGlobal = _node("SetGlobal", "name value line")
Unary = _node("Unary", "op operand line")
Binary = _node("Binary", "op left right line")
Logical = _node("Logical", "op left right")
Call = _node("Call", "callee args line")
Invoke = _node("Invoke", "obj name args line")
GetField = _node("GetField", "obj name line")
SetField = _node("SetField", "obj name value line")
Index = _node("Index", "obj index line")
SetIndex = _node("SetIndex", "obj index value line")
FnExpr = _node("FnExpr", "fn")

# statements
ExprStmt = _node("ExprStmt", "expr")
DefLocal = _node("DefLocal", "index expr")  # slot in the innermost scope
DefGlobal = _node("DefGlobal", "name expr")
RecDecl = _node("RecDecl", "name fields methods is_local index")
If = _node("If", "cond then other")
While = _node("While", "cond body")
ForRange = _node("ForRange", "scope start end body line")
ForList = _node("ForList", "scope seq body line")
Match = _node("Match", "subject arms line")
Return = _node("Return", "expr")
Break = _node("Break", "")
Continue = _node("Continue", "")
Block = _node("Block", "scope stmts")

# functions and patterns
Function = _node("Function", "name params scope body")  # params share `scope` with the body
Arm = _node("Arm", "scope pattern guard body")
PWild = _node("PWild", "")
PBind = _node("PBind", "index")
PLit = _node("PLit", "value")
PList = _node("PList", "items rest")  # rest: None, -1 (".._"), or a slot index
PRec = _node("PRec", "name target subs line")  # target: Local/Global node
