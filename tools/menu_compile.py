#!/usr/bin/env python3
"""Compiles client/menu/levels.as (a small part of ActionScript 2) and the list of game rules (tools/rules_gen.py) to
Flash bytecode and writes it as client/injector/menu_page.inc. Usage: menu_compile.py [--check] [source] [output]"""
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rules_gen  # noqa: E402

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TOKEN = re.compile(r'\s+|//[^\n]*|(?P<num>\d+)|(?P<str>"[^"\\\n]*")|(?P<name>[A-Za-z_$][\w$]*)'
                   r'|(?P<op>==|!=|<=|>=|&&|\|\||[-+*/%<>=!(){}\[\];,.])')
KEYWORDS = {"var", "function", "if", "else", "while", "return", "new", "instanceof", "this", "super", "true",
            "false", "null", "undefined", "extends", "trace"}
# preload this = register 1; no arguments object; super = register 2 in constructors
FLAGS, FLAGS_SUPER = 0x0029, 0x0019


def tokens(src):
    out, at = [], 0
    while at < len(src):
        m = TOKEN.match(src, at)
        if not m:
            raise SyntaxError("line %d: %r" % (src.count("\n", 0, at) + 1, src[at:at + 20]))
        if m.lastgroup:
            out.append((m.lastgroup, m.group(), src.count("\n", 0, at) + 1))
        at = m.end()
    return out + [("end", "", 0)]


def push(*values):
    body = b""
    for kind, v in values:
        if kind == "str":
            body += b"\0" + v.encode("latin1") + b"\0"
        elif kind == "int":
            body += b"\x07" + struct.pack("<i", v)
        elif kind == "reg":
            body += b"\x04" + bytes([v])
        elif kind == "bool":
            body += b"\x05" + bytes([v])
        else:
            body += {"null": b"\x02", "undefined": b"\x03"}[kind]
    return b"\x96" + struct.pack("<H", len(body)) + body


def branch(op, distance):
    return bytes([op]) + struct.pack("<Hh", 2, distance)


class Compiler:
    """Expressions compile to code that leaves one value on the stack."""

    def __init__(self, src):
        self.t, self.i = tokens(src), 0
        self.scopes = []  # per function: {"regs": name -> register, "super": register or None}

    def peek(self, value=None):
        return self.t[self.i][1] == value and self.t[self.i][0] != "str"

    def take(self, value=None):
        kind, text, line = self.t[self.i]
        if value is not None and (text != value or kind == "str"):
            raise SyntaxError("line %d: %r where %r was expected" % (line, text, value))
        self.i += 1
        return text

    def accept(self, value):
        if self.peek(value):
            self.i += 1
            return True
        return False

    def name(self):
        kind, text, line = self.t[self.i]
        if kind != "name" or text in KEYWORDS:
            raise SyntaxError("line %d: %r is not a name" % (line, text))
        self.i += 1
        return text

    def program(self):
        # Top-level variables live in registers too: DoInitAction code has four of them.
        self.scopes.append({"regs": {}, "super": None, "first": 0})
        code = b""
        while self.t[self.i][0] != "end":
            code += self.statement()
        if len(self.scopes[-1]["regs"]) > 4:
            raise SyntaxError("more than 4 top-level variables")
        return code + b"\0"

    def register(self, name):
        s = self.scopes[-1]
        if name not in s["regs"]:
            s["regs"][name] = s["first"] + len(s["regs"])
        return s["regs"][name]

    def block(self):
        self.take("{")
        code = b""
        while not self.accept("}"):
            code += self.statement()
        return code

    def statement(self):
        if self.accept("var"):
            name = self.name()
            self.take("=")
            value = self.expression()
            self.take(";")
            return value + b"\x87\x01\0" + bytes([self.register(name)]) + b"\x17"
        if self.accept("if"):
            self.take("(")
            test = self.expression()
            self.take(")")
            yes = self.block()
            no = b""
            if self.accept("else"):
                no = self.statement() if self.peek("if") else self.block()
            if no:
                yes += branch(0x99, len(no))
            return test + b"\x12" + branch(0x9D, len(yes)) + yes + no
        if self.accept("while"):
            self.take("(")
            test = self.expression()
            self.take(")")
            body = self.block()
            head = test + b"\x12" + branch(0x9D, len(body) + 5)
            return head + body + branch(0x99, -(len(head) + len(body) + 5))
        if self.accept("return"):
            code = push(("undefined", 0)) if self.peek(";") else self.expression()
            self.take(";")
            return code + b"\x3e"
        if self.accept("extends"):
            self.take("(")
            sub = self.expression()
            self.take(",")
            base = self.expression()
            self.take(")")
            self.take(";")
            return sub + base + b"\x69"
        if self.accept("trace"):  # for tests only
            self.take("(")
            code = self.expression()
            self.take(")")
            self.take(";")
            return code + b"\x26"
        if self.accept("super"):
            args, n = self.arguments()
            self.take(";")
            return args + push(("int", n), ("reg", self.scopes[-1]["super"]), ("undefined", 0)) + b"\x52\x17"
        start = self.i
        target = self.postfix(store=True)
        if self.accept("="):
            value = self.expression()
            self.take(";")
            if target[0] == "var":
                return value + b"\x87\x01\0" + bytes([self.known(target[1])]) + b"\x17"
            return target[1] + value + b"\x4f"
        self.i = start
        code = self.expression()
        self.take(";")
        return code + b"\x17"

    def known(self, name):
        regs = self.scopes[-1]["regs"]
        if name not in regs:
            raise SyntaxError("%s was not declared" % name)
        return regs[name]

    def expression(self):
        return self.either()

    def either(self):
        left = self.both()
        while self.accept("||"):
            right = self.both()
            left += b"\x4c" + branch(0x9D, 1 + len(right)) + b"\x17" + right
        return left

    def both(self):
        left = self.compare()
        while self.accept("&&"):
            right = self.compare()
            left += b"\x4c\x12" + branch(0x9D, 1 + len(right)) + b"\x17" + right
        return left

    def compare(self):
        left = self.sum()
        ops = {"==": b"\x49", "!=": b"\x49\x12", "<": b"\x48", ">": b"\x67", "<=": b"\x67\x12", ">=": b"\x48\x12",
               "instanceof": b"\x54"}
        while self.t[self.i][0] != "str" and self.t[self.i][1] in ops:
            op = self.take()
            left += self.sum() + ops[op]
        return left

    def sum(self):
        left = self.product()
        while self.peek("+") or self.peek("-"):
            op = self.take()
            left += self.product() + (b"\x47" if op == "+" else b"\x0b")
        return left

    def product(self):
        left = self.unary()
        while self.peek("*") or self.peek("/") or self.peek("%"):
            op = self.take()
            left += self.unary() + {"*": b"\x0c", "/": b"\x0d", "%": b"\x3f"}[op]
        return left

    def unary(self):
        if self.accept("!"):
            return self.unary() + b"\x12"
        if self.accept("-"):
            return push(("int", -int(self.take())))
        return self.postfix()

    def arguments(self):
        self.take("(")
        args = []
        while not self.accept(")"):
            args.append(self.expression())
            if not self.peek(")"):
                self.take(",")
        return b"".join(reversed(args)), len(args)

    def postfix(self, store=False):
        """store: returns ("var", name) or ("member", code for object and name) for an assignment."""
        kind, text, line = self.t[self.i]
        member = None  # code for object and name, not read yet
        plain = None   # a bare name, not read yet
        code = b""
        if self.accept("("):
            code = self.expression()
            self.take(")")
        elif self.accept("["):
            items = []
            while not self.accept("]"):
                items.append(self.expression())
                if not self.peek("]"):
                    self.take(",")
            code = b"".join(reversed(items)) + push(("int", len(items))) + b"\x42"
        elif self.accept("function"):
            code = self.function()
        elif self.accept("new"):
            path = [self.name()]
            while self.accept("."):
                path.append(self.name())
            args, n = self.arguments()
            code = args + push(("int", n))
            if len(path) == 1 and path[0] in self.scopes[-1]["regs"]:  # a class in a variable: no method name
                code += self.read(path[0]) + push(("undefined", 0)) + b"\x53"
            elif len(path) == 1:
                code += push(("str", path[0])) + b"\x40"
            else:
                code += self.read(path[0])
                for part in path[1:-1]:
                    code += push(("str", part)) + b"\x4e"
                code += push(("str", path[-1])) + b"\x53"
        elif kind == "num":
            self.i += 1
            code = push(("int", int(text)))
        elif kind == "str":
            self.i += 1
            code = push(("str", text[1:-1]))
        elif text in ("true", "false"):
            self.i += 1
            code = push(("bool", text == "true"))
        elif text in ("null", "undefined"):
            self.i += 1
            code = push((text, 0))
        elif self.accept("this"):
            code = push(("reg", 1))
        else:
            plain = self.name()
        while True:
            if self.peek("."):
                self.take()
                code = self.value(code, member, plain)
                plain, member = None, code + push(("str", self.t[self.i][1]))
                self.take()
            elif self.peek("["):
                self.take()
                code = self.value(code, member, plain)
                plain, member = None, code + self.expression()
                self.take("]")
            elif self.peek("("):
                args, n = self.arguments()
                if member is not None:
                    code = args + push(("int", n)) + member + b"\x52"
                else:
                    code = args + push(("int", n), ("str", plain)) + b"\x3d"
                member = plain = None
            else:
                break
        if store:
            return ("var", plain) if plain is not None else ("member", member)
        return self.value(code, member, plain)

    def value(self, code, member, plain):
        if plain is not None:
            return self.read(plain)
        return member + b"\x4e" if member is not None else code

    def read(self, name):
        regs = self.scopes[-1]["regs"]
        if name in regs:
            return push(("reg", regs[name]))
        if len(self.scopes) > 1 and name in self.scopes[0]["regs"]:
            name = "acr" + name  # see main(): copies in _global for the functions
            return push(("str", "_global")) + b"\x1c" + push(("str", name)) + b"\x4e"
        return push(("str", name)) + b"\x1c"

    def function(self):
        # Constructors are the functions that call super.
        depth, j, calls_super = 0, self.i, False
        while True:
            calls_super |= self.t[j][1] == "super"
            depth += {"{": 1, "}": -1}.get(self.t[j][1], 0) if self.t[j][0] == "op" else 0
            if self.t[j][1] == "}" and depth == 0:
                break
            j += 1
        first = 3 if calls_super else 2
        self.scopes.append({"regs": {}, "super": 2 if calls_super else None, "first": first})
        self.take("(")
        names = []
        while not self.accept(")"):
            names.append(self.name())
            if not self.peek(")"):
                self.take(",")
        head = b"".join(bytes([self.register(n)]) + n.encode() + b"\0" for n in names)
        body = self.block()
        regs = self.scopes.pop()["regs"]
        head = b"\0" + struct.pack("<HBH", len(names), first + len(regs), FLAGS_SUPER if calls_super else FLAGS) + head
        head += struct.pack("<H", len(body))
        return b"\x8e" + struct.pack("<H", len(head)) + head + body


def rule_lists():
    """The rules as texts in _global.acrText: rows end with ~, their fields with |."""
    modes, abilities, pages = rules_gen.read()
    lists = {"mode names": [(m[0], m[3]) for m in modes], "ability ids": [(a[0], a[2]) for a in abilities]}
    lists.update({name: [(key, unit[0] if unit != "on" else "b", unit[1:2] if unit != "on" else "", low, high, title)
                         for key, unit, low, high, title in rows] for name, rows in pages.items()})
    return "_global.acrText = new Object();\n" + "".join(
        '_global.acrText["%s"] = "%s";\n' % (name, "~".join("|".join(map(str, row)) for row in rows))
        for name, rows in lists.items())


def compile_page(src):
    src = rule_lists() + src
    # Functions can't see the registers of the code around them, so W and Tree get copies in _global.
    c = Compiler(src)
    code = c.program()
    used = [n for n in c.scopes[0]["regs"] if push(("str", "acr" + n)) in code]
    if used:
        for n in used:
            src = re.sub(r"(var %s = [^;]*;)" % n, r"\1 _global.acr%s = %s;" % (n, n), src, count=1)
        code = Compiler(src).program()
    return code


def main():
    args = [a for a in sys.argv[1:] if a != "--check"]
    src = args[0] if args else os.path.join(HERE, "client", "menu", "levels.as")
    out = args[1] if len(args) > 1 else os.path.join(HERE, "client", "injector", "menu_page.inc")
    with open(src) as f:
        code = compile_page(f.read())
    text = "// Made by tools/menu_compile.py from client/menu/levels.as; do not edit.\n"
    text += "\n".join(",".join("0x%02x" % b for b in code[i:i + 24]) + "," for i in range(0, len(code), 24)) + "\n"
    if "--check" in sys.argv:
        with open(out) as f:
            if f.read() != text:
                sys.exit("%s is out of date: run tools/menu_compile.py" % out)
        return
    with open(out, "w") as f:
        f.write(text)
    print("%d bytes of bytecode" % len(code))


if __name__ == "__main__":
    main()
