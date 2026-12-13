#!/usr/bin/env python3
"""
emit_js.py — the JavaScript backend.  One of N; see scriptgen_core.py's
docstring for how to add another without touching this file or that one.

What lives here is everything that is true only because the target is
QuickJS:

  * the `JS_NewInt32` / `JS_ToFloat64` marshalling tables and the argv
    indexing that walks them, including the JSValue OWNERSHIP rules -- a
    JS_ToCString must be freed, and a JSValue built for an array element is
    consumed by JS_SetPropertyUint32 and must NOT be freed again;
  * how a member with more than one output is returned.  QuickJS has one
    return value where Lua has a stack, so N outputs become an Array of N,
    exactly the flattening emit_python.py applies to build its tuple.  ONE
    output is returned bare, so the common case reads like JavaScript;
  * where `s` comes from.  Lua carries it in a closure upvalue; here it is
    the CONTEXT OPAQUE, set once by js_create.  Both are backend mechanisms
    for the same ABI fact -- the guard `s->have_host && s->host.<member>`
    below is the fact, and it is not optional in any backend;
  * `scripting/js/src/jce_script_bindings_js.gen.{c,h}` -- this backend's two
    committed artefacts;
  * registration parity for the JS installer, which registers through a
    JSCFunctionListEntry table and would be invisible to emit_lua.py's
    `register_binding(L, s, ...)` regex.

A .jcejs script sees these as methods on a global `jce` object, under the
same names the other four languages use.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from scriptgen_core import (                               # noqa: E402
    Artefact,
    C_ZERO,
    HEADER,
    HostMember,
    Param,
    REPO_ROOT,
    ScriptBackend,
    c_literal,
    flatten_pod,
    js_byte_span,
    out_params,
    script_in_params,
)

GEN_C = REPO_ROOT / "scripting/js/src/jce_script_bindings_js.gen.c"
GEN_H = REPO_ROOT / "scripting/js/src/jce_script_bindings_js.gen.h"


def _js_entries(man: dict) -> list[dict]:
    return man["expose"] + man.get("js_expose", [])


# -- Marshalling -------------------------------------------------------------

def _new_value(c_type: str, expr: str) -> str:
    """A C expression building the JSValue for `expr` of type `c_type`.

    Preserve the unsignedness of uint32_t and the generation bits of an
    entity ID. Flecs uses 32 bits for the entity and 16 for the generation,
    so both fit exactly in a JavaScript Number."""
    if c_type == "bool":
        return "JS_NewBool(ctx, " + expr + ")"
    if c_type in ("float", "double"):
        return "JS_NewFloat64(ctx, (double)" + expr + ")"
    if c_type == "uint32_t":
        return "JS_NewUint32(ctx, (uint32_t)" + expr + ")"
    if c_type in ("uint64_t", "JceScriptEntity"):
        # Keep the Number ABI for IDs within the exact integer range.
        return "JS_NewFloat64(ctx, (double)" + expr + ")"
    if c_type in ("const char *", "char *"):
        return "JS_NewString(ctx, " + expr + ")"
    return "JS_NewInt32(ctx, (int32_t)" + expr + ")"


def _read_arg(p: Param, idx: int, ent: dict) -> list[str]:
    """Read argv[idx] into a local named p.name.  Returns C lines.

    Anything that can allocate (a string) is recorded by the caller so the
    single cleanup path frees it.  QuickJS does not free a JS_ToCString for
    you, and a binding that leaks one leaks it on EVERY call from a script."""
    opt = ent.get("optional") or {}
    t = p.c_type

    if p.arity > 0:            # `const T name[N]` -- ONE JS argument, an array
        base = t[len("const "):] if t.startswith("const ") else t
        cast = "(float)" if base == "float" else "(" + base + ")"
        return [
            base + " " + p.name + "[" + str(p.arity) + "] = { 0 };",
            "{",
            "    int ai;",
            "    for (ai = 0; ai < " + str(p.arity) + "; ++ai) {",
            "        double ad = 0.0;",
            "        JSValue ae = JS_GetPropertyUint32(ctx, argv[" + str(idx)
            + "], (uint32_t)ai);",
            "        int abad = js_read_number(ctx, &ad, ae) < 0;",
            "        JS_FreeValue(ctx, ae);",
            "        if (abad) goto fail;",
            "        " + p.name + "[ai] = " + cast + "ad;",
            "    }",
            "}",
        ]

    if t == "const char *":
        # ASSIGNMENT ONLY, into two hoisted locals -- _emit_one declares them
        # at the top of the function.  Two, not one, and that is the whole
        # point: <name>_cs is what JS_ToCString OWNS and the cleanup path
        # frees, while <name> is what the host member is called with.  They
        # differ exactly when an `optional` default supplies a STRING LITERAL,
        # and freeing that literal is a heap corruption a one-variable version
        # cannot even express.
        #
        # Hoisted because a `goto fail` from an earlier argument jumps over any
        # declaration that follows it, leaving the cleanup path reading an
        # indeterminate pointer and freeing it (MSVC C4700 -- a real crash).
        convert = [p.name + "_cs = JS_ToCStringLen(ctx, &" + p.name
                   + "_len, argv[" + str(idx) + "]);",
                   "if (!" + p.name + "_cs) goto fail;",
                   "if (memchr(" + p.name + "_cs, '\\0', " + p.name + "_len)) {",
                   '    JS_ThrowTypeError(ctx, "string argument contains NUL");',
                   "    goto fail;", "}"]
        read = ["if (argc > " + str(idx) + " && !JS_IsUndefined(argv[" + str(idx)
                + "]) && !JS_IsNull(argv[" + str(idx) + "])) {"]
        read += ["    " + line for line in convert]
        read += ["}"]
        if p.name in opt and opt[p.name] is None:
            return read + [p.name + " = " + p.name + "_cs;"]
        if p.name in opt:
            return read + [p.name + " = " + p.name + "_cs ? " + p.name + "_cs : "
                           + c_literal(opt[p.name]) + ";"]
        return convert + [p.name + " = " + p.name + "_cs;"]

    if t == "bool":
        if p.name in opt:
            return [
                "bool " + p.name + " = (argc > " + str(idx)
                + " && !JS_IsUndefined(argv[" + str(idx) + "]))",
                "    ? (JS_ToBool(ctx, argv[" + str(idx) + "]) != 0) : "
                + c_literal(opt[p.name]) + ";",
            ]
        # `strict` is a Lua rendering of "reject a non-boolean" through
        # luaL_checktype.  JS has no such call and its own coercion is what a
        # script author expects, so the modifier is READ and deliberately
        # renders as the ordinary truthiness read; the contract it describes
        # (this argument is a boolean) is unchanged.
        return ["bool " + p.name + " = JS_ToBool(ctx, argv[" + str(idx)
                + "]) != 0;"]

    # Every remaining scalar is a number.  Read as a double and cast: a script
    # that passes 3.7 for an int gets truncation, which is also what JS_ToInt32
    # does, but JS_ToFloat64 additionally accepts the numeric strings JS itself
    # accepts everywhere else.
    cast = ""
    if t == "float":
        cast = "(float)"
    elif t != "double":
        cast = "(" + t + ")"
    d = c_literal(opt[p.name]) if p.name in opt else "0.0"
    lines = ["double " + p.name + "_d = " + str(d) + ";"]
    if p.name in opt:
        lines += [
            "if (argc > " + str(idx) + " && !JS_IsUndefined(argv[" + str(idx)
            + "]) &&",
            "    js_read_number(ctx, &" + p.name + "_d, argv[" + str(idx)
            + "]) < 0) goto fail;",
        ]
    else:
        lines += [
            "if (js_read_number(ctx, &" + p.name + "_d, argv[" + str(idx)
            + "]) < 0) goto fail;",
        ]
    lines.append(t + " " + p.name + " = " + cast + p.name + "_d;")
    return lines


def _returns(pushes: list[tuple[str, str]], indent: str) -> list[str]:
    """Return the flattened slots: bare when there is one, an Array when more.

    An Array and not an object: the published contract names the slots in
    order and gives no key for them, so an object would be this backend
    inventing names the other four do not have."""
    if not pushes:
        return [indent + "ret = JS_UNDEFINED;"]
    if len(pushes) == 1:
        t, e = pushes[0]
        return [indent + "ret = " + _new_value(t, e) + ";"]
    lines = [indent + "ret = JS_NewArray(ctx);"]
    for i, (t, e) in enumerate(pushes):
        lines.append(indent + "JS_SetPropertyUint32(ctx, ret, " + str(i) + ", "
                     + _new_value(t, e) + ");")
    return lines


def _emit_one(m: HostMember, ent: dict, header_text: str) -> str:
    """Emit ONE binding.  Every branch keeps `s->have_host && s->host.<member>`;
    that guard is required by the short-struct ABI and no manifest field turns
    it off (spec 5.5)."""
    name, shape = ent["name"], ent["shape"]
    bind = ent.get("bind_args") or {}
    body: list[str] = []
    strings: list[str] = []       # JS_ToCString results this body must free

    ins = script_in_params(m, ent)
    outs = out_params(m)
    span = js_byte_span(m)
    idx = 0
    args = ["s->host.user"]
    for p in ins:
        if span and p == span[0]:
            length = span[1].name
            # The terminal view is acquired after every coercion. No JS
            # call can detach or resize its buffer before the host copies it.
            body += [
                f"if (argc <= {idx} || JS_GetTypedArrayType(argv[{idx}]) != JS_TYPED_ARRAY_UINT8) {{",
                '    JS_ThrowTypeError(ctx, "expected a Uint8Array");',
                "    goto fail;",
                "}",
                f"size_t {length}_len = 0;",
                f"const uint8_t *{p.name} = JS_GetUint8Array(ctx, &{length}_len, argv[{idx}]);",
                f"if (!{p.name}) goto fail;",
                f"if ({length}_len > UINT32_MAX) {{",
                '    JS_ThrowRangeError(ctx, "byte view is too large");',
                "    goto fail;",
                "}",
            ]
            args += [p.name, f"(uint32_t){length}_len"]
            break
        if p.name in bind:
            args.append("(" + p.c_type + ")" + c_literal(bind[p.name]))
            continue
        if ent.get("index_base") and p is ins[0]:
            body += [
                "double js_" + p.name + "_d = 0.0;",
                "if (js_read_number(ctx, &js_" + p.name + "_d, argv[" + str(idx)
                + "]) < 0) goto fail;",
                "long js_" + p.name + " = (long)js_" + p.name + "_d;",
            ]
            args.append("(" + p.c_type + ")(js_" + p.name + " - "
                        + str(ent["index_base"]) + ")")
            idx += 1
            continue
        body += _read_arg(p, idx, ent)
        if p.c_type == "const char *" and p.arity == 0:
            strings.append(p.name)
        args.append(p.name)
        idx += 1                  # a const T[N] input is ONE argument here

    guard = "s->have_host && s->host." + m.name
    tail: list[str] = []

    if shape == "void_call":
        if outs:
            raise SystemExit("error: " + name + ": void_call with an out parameter")
        tail += ["if (" + guard + ")",
                 "    s->host." + m.name + "(" + ", ".join(args) + ");",
                 "ret = JS_UNDEFINED;"]

    elif shape == "value_return":
        absent = ent.get("absent_value")
        if isinstance(absent, dict):
            default = absent["param"]
        elif absent is not None:
            default = c_literal(absent) + ("f" if m.ret == "float"
                                           and isinstance(absent, float) else "")
        else:
            default = C_ZERO[m.ret]
        tail += [m.ret + " v = (" + guard + ")",
                 "            ? s->host." + m.name + "(" + ", ".join(args)
                 + ") : " + str(default) + ";"]
        if "clamp_min" in ent:
            tail += ["if (v < " + c_literal(ent["clamp_min"]) + ")",
                     "    v = " + c_literal(ent["clamp_min"]) + ";"]
        if m.ret == "const char *":
            fallback = default if isinstance(absent, dict) else '""'
            tail.append("ret = JS_NewString(ctx, v ? v : " + str(fallback) + ");")
        else:
            tail.append("ret = " + _new_value(m.ret, "v") + ";")

    elif shape == "void_out_array":
        o = outs[0]
        zeros = ", ".join([C_ZERO[o.c_type]] * o.arity)
        tail += [o.c_type + " " + o.name + "[" + str(o.arity) + "] = { " + zeros
                 + " };",
                 "if (" + guard + ")",
                 "    s->host." + m.name + "(" + ", ".join(args + [o.name]) + ");"]
        tail += _returns([(o.c_type, o.name + "[" + str(i) + "]")
                          for i in range(o.arity)], "")

    elif shape == "fallible_out":
        pushes: list[tuple[str, str]] = []
        decls: list[str] = []
        call_args = list(args)
        for o in outs:
            if o.arity > 0:
                decls.append(o.c_type + " " + o.name + "[" + str(o.arity) + "];")
                call_args.append(o.name)
                pushes += [(o.c_type, o.name + "[" + str(i) + "]")
                           for i in range(o.arity)]
            elif o.c_type not in C_ZERO:
                decls += [o.c_type + " " + o.name + ";",
                          "memset(&" + o.name + ", 0, sizeof " + o.name + ");"]
                call_args.append("&" + o.name)
                pushes += [(t, o.name + "." + e)
                           for e, t in flatten_pod(header_text, o.c_type)]
            else:
                decls.append(o.c_type + " " + o.name + " = "
                             + C_ZERO[o.c_type] + ";")
                call_args.append("&" + o.name)
                pushes.append((o.c_type, o.name))
        miss = ent.get("miss_value")
        miss_expr = ("JS_NULL" if miss is None
                     else _new_value("int", c_literal(miss)))
        tail += decls
        if ent.get("index_base"):
            first = ins[0].name
            tail += ["if (js_" + first + " < " + str(ent["index_base"])
                     + " || !s->have_host || !s->host." + m.name + " ||",
                     "    !s->host." + m.name + "(" + ", ".join(call_args)
                     + ")) {",
                     "    ret = " + miss_expr + ";   /* miss */",
                     "} else {"]
            tail += _returns(pushes, "    ")
            tail.append("}")
        else:
            tail += ["if (" + guard + " &&",
                     "    s->host." + m.name + "(" + ", ".join(call_args)
                     + ")) {"]
            tail += _returns(pushes, "    ")
            tail += ["} else {", "    ret = " + miss_expr + ";   /* miss */", "}"]

    elif shape in ("first_and_count", "entity_table"):
        o = outs[0]
        cap = ent["out_capacity"]
        tail += [o.c_type + " found[" + str(cap) + "];", "int n = 0;",
                 "if (" + guard + ")",
                 "    n = s->host." + m.name + "("
                 + ", ".join(args + ["found", str(cap)]) + ");"]
        if shape == "first_and_count":
            tail += ["ret = JS_NewArray(ctx);",
                     "JS_SetPropertyUint32(ctx, ret, 0,",
                     "                     n > 0 ? "
                     + _new_value(o.c_type, "found[0]") + " : JS_NULL);",
                     "JS_SetPropertyUint32(ctx, ret, 1, "
                     + _new_value("int", "n") + ");"]
        else:
            tail += ["{", "    int fi;", "    ret = JS_NewArray(ctx);",
                     "    for (fi = 0; fi < n; ++fi)",
                     "        JS_SetPropertyUint32(ctx, ret, (uint32_t)fi,",
                     "                             "
                     + _new_value(o.c_type, "found[fi]") + ");",
                     "}"]

    elif shape == "owned_string_release":
        rel = ent["release"]
        tail += ["char *owned = NULL;", "if (" + guard + " && s->host." + rel + ")",
                 "    owned = s->host." + m.name + "(" + ", ".join(args) + ");",
                 "if (owned) {", "    ret = JS_NewString(ctx, owned);",
                 # QuickJS returns JS_EXCEPTION on OOM, so retire before
                 # returning either the copied string or that exception.
                 "    s->host." + rel
                 + "(s->host.user, owned);",
                 "} else {", "    ret = JS_NULL;", "}"]
    else:
        raise SystemExit("error: " + name + ": unknown shape " + repr(shape))

    # -- assemble -----------------------------------------------------------
    head = ["static JSValue js_jce_" + name
            + "(JSContext *ctx, JSValueConst this_val,",
            " " * (len("static JSValue js_jce_" + name) + 1)
            + "int argc, JSValueConst *argv)",
            "{",
            "    JceJsScript *s = (JceJsScript *)JS_GetContextOpaque(ctx);",
            "    JSValue ret = JS_UNDEFINED;"]
    for sname in strings:
        head.append("    const char *" + sname + " = NULL, *" + sname
                    + "_cs = NULL;")
        head.append("    size_t " + sname + "_len = 0;")
    head += ["    (void)this_val; (void)argc; (void)argv;",
             "    if (!s) return JS_UNDEFINED;"]
    out = head + [("    " + ln if ln else "") for ln in body + tail]
    for sname in strings:
        out.append("    if (" + sname + "_cs) JS_FreeCString(ctx, " + sname
                   + "_cs);")
    out.append("    return ret;")
    if any("goto fail" in ln for ln in body):
        out.append("fail:")
        for sname in strings:
            out.append("    if (" + sname + "_cs) JS_FreeCString(ctx, " + sname
                       + "_cs);")
        out.append("    return JS_EXCEPTION;")
    out.append("}")
    return "\n".join(out) + "\n"


_C_BANNER = """\
/* jce_script_bindings_js.gen.c - GENERATED. DO NOT EDIT.
 *
 *   python tools/scriptgen/gen_script_bindings.py --write
 *
 * Source of truth: struct JceScriptHost in
 * engine/include/jce/middleware/script/jce_script.h (C types, arity,
 * parameter names) joined with the exposure decisions in
 * engine/src/middleware/script/script_exposure.json (name, shape, modifiers).
 *
 * This file is owned WHOLE by the generator.  There are no sentinel-delimited
 * regions: a tool that rewrites part of a file containing hand-written code
 * eventually eats the hand-written code.
 *
 * EVERY host-table binding guards the member before calling it, and that is not
 * optional.  jce_script_vm_create copies min(host_size, sizeof s->host) over
 * a zeroed table, so a member an older caller's header did not have stays
 * NULL and calling it unguarded jumps through whatever followed the caller's
 * shorter object.
 *
 * The guard has TWO spellings and grepping for only the first will convince
 * you this file is broken when it is not:
 *
 *     s->have_host && s->host.<member>          @PLAIN@ functions
 *     !s->have_host || !s->host.<member>        @FOLDED@ (@FOLDED_NAMES@),
 *                                               where an index_base binding
 *                                               folds the guard into its
 *                                               early return
 *
 * `s` is the CONTEXT OPAQUE, set once by js_create.  A binding reached with a
 * NULL opaque returns undefined rather than dereferencing it: that state is
 * unreachable through jce_script_vm_create, and a crash would be a worse
 * answer than a no-op if some future path ever made it reachable.
 */

#include "jce_script_bindings_js.gen.h"

#include <math.h>
#include <string.h>

"""


def _c_banner(man: dict) -> str:
    """The banner, with its two guard-spelling counts DERIVED.

    Written out by hand they are a claim nothing enforces: adding a second
    index_base binding would silently make the numbers false, and a reader who
    greps the first spelling concludes the file is broken."""
    entries = _js_entries(man)
    folded = [e["name"] for e in entries if e.get("index_base")]
    plain = len(entries) - len(folded)
    return (_C_BANNER
            .replace("@PLAIN@", str(plain))
            .replace("@FOLDED_NAMES@", ", ".join("jce." + n for n in folded))
            .replace("@FOLDED@", str(len(folded)) + " function"
                                 + ("" if len(folded) == 1 else "s")))


# Opt-in JS backend utilities use no cross-VM JceScriptHost table slots.
_PROJECT_FRAME_UTIL = """\
/* Most frame-time calls carry JS numbers already. Decode those two JSValue
 * representations locally. All other values keep QuickJS's coercion rules,
 * including exceptions and user-defined valueOf callbacks. */
static inline int js_read_number(JSContext *ctx, double *out, JSValueConst value)
{
    const int tag = JS_VALUE_GET_TAG(value);
    if (tag == JS_TAG_INT) {
        *out = JS_VALUE_GET_INT(value);
        return 0;
    }
    if (JS_TAG_IS_FLOAT64(tag)) {
        *out = JS_VALUE_GET_FLOAT64(value);
        return 0;
    }
    return JS_ToFloat64(ctx, out, value);
}

static bool js_project_frame_view(JSContext *ctx, JSValueConst value,
                                  const uint8_t **data, uint32_t *size)
{
    size_t length;
    if (JS_GetTypedArrayType(value) != JS_TYPED_ARRAY_UINT8) {
        JS_ThrowTypeError(ctx, "project frame data must be Uint8Array");
        return false;
    }
    JSValue buffer = JS_GetTypedArrayBuffer(ctx, value, NULL, &length, NULL);
    if (JS_IsException(buffer)) return false;
    /* The argument keeps its buffer alive until the native callback returns. */
    JS_FreeValue(ctx, buffer);
    if (length > UINT32_MAX) {
        JS_ThrowRangeError(ctx, "project frame data is too large");
        return false;
    }
    *size = (uint32_t)length;
    *data = length ? JS_GetUint8Array(ctx, &length, value) : NULL;
    return !*size || *data != NULL;
}

static JSValue js_submit_project_frame(JSContext *ctx, JSValueConst this_val,
                                       int argc, JSValueConst *argv)
{
    double time_seconds;
    const uint8_t *bytes[3];
    uint32_t sizes[3];
    uint32_t channel = 0;
    (void)this_val;
    if (argc < 4 || argc > 5 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "submitProjectFrame expects time, three byte views and an optional channel");
    if (JS_ToFloat64(ctx, &time_seconds, argv[0]) < 0) return JS_EXCEPTION;
    if (!isfinite(time_seconds))
        return JS_ThrowRangeError(ctx, "project frame time must be finite");
    if (argc == 5 && !JS_IsUndefined(argv[4])) {
        double value;
        if (!JS_IsNumber(argv[4]))
            return JS_ThrowTypeError(ctx, "project frame channel must be a number");
        if (JS_ToFloat64(ctx, &value, argv[4]) < 0) return JS_EXCEPTION;
        if (!isfinite(value) || value < 0.0 || value > (double)UINT32_MAX ||
            value != (double)(uint32_t)value)
            return JS_ThrowRangeError(ctx, "project frame channel must be a uint32");
        channel = (uint32_t)value;
    }
    for (int i = 0; i < 3; ++i) {
        if (!js_project_frame_view(ctx, argv[i + 1], &bytes[i], &sizes[i]))
            return JS_EXCEPTION;
    }
    return JS_NewBool(ctx, jce_script_js_submit_project_frame(channel, time_seconds,
        bytes[0], sizes[0], bytes[1], sizes[1], bytes[2], sizes[2]));
}

static bool js_install_project_frame_util(JSContext *ctx, JSValue jce)
{
    if (!jce_script_js_has_project_frame_sink()) return true;
    JSValue util = JS_NewObject(ctx);
    if (JS_IsException(util)) return false;
    JSValue submit = JS_NewCFunction(ctx, js_submit_project_frame,
                                    "submitProjectFrame", 4);
    if (JS_IsException(submit) ||
        JS_SetPropertyStr(ctx, util, "submitProjectFrame", submit) < 0) {
        JS_FreeValue(ctx, util);
        return false;
    }
    return JS_SetPropertyStr(ctx, jce, "util", util) >= 0;
}

"""


def emit_bindings_c(members: list[HostMember], man: dict) -> str:
    by = {m.name: m for m in members}
    header_text = HEADER.read_text(encoding="utf-8")
    out = [_c_banner(man), _PROJECT_FRAME_UTIL]
    for e in _js_entries(man):
        m = by[e["vtable"]]
        doc = e.get("doc")
        out.append("/* jce." + e["name"] + " - shape: " + e["shape"]
                   + (("\n * " + doc) if doc else "") + " */\n")
        out.append(_emit_one(m, e, header_text))
        out.append("\n")

    out.append("const char *const JCE_SCRIPT_JS_BINDING_NAMES[] = {\n")
    out += ['    "' + e["name"] + '",\n' for e in _js_entries(man)]
    out.append("};\n\n")

    out.append("static const JSCFunctionListEntry k_jce_fns[] = {\n")
    for e in _js_entries(man):
        m = by[e["vtable"]]
        n = len(script_in_params(m, e)) - int(js_byte_span(m) is not None)
        out.append('    JS_CFUNC_DEF("' + e["name"] + '", ' + str(n)
                   + ", js_jce_" + e["name"] + "),\n")
    out.append("};\n\n")

    out.append(
        "bool jce_script_js_install_bindings(JceJsScript *s)\n"
        "{\n"
        "    JSValue global, jce;\n"
        "    if (!s || !s->ctx) return false;\n"
        "    global = JS_GetGlobalObject(s->ctx);\n"
        "    jce = JS_NewObject(s->ctx);\n"
        "    if (JS_IsException(jce)) {\n"
        "        JS_FreeValue(s->ctx, jce);\n"
        "        JS_FreeValue(s->ctx, global);\n"
        "        return false;\n"
        "    }\n"
        "    JS_SetPropertyFunctionList(s->ctx, jce, k_jce_fns,\n"
        "                               (int)(sizeof k_jce_fns"
        " / sizeof k_jce_fns[0]));\n")
    for c in man["constants"]:
        out.append("    /* " + c["name"] + ": " + c["kind"]
                   + " - not a function, so no\n"
                   "     * JS_CFUNC_DEF and no registration regex can see it."
                   " */\n")
        out.append('    JS_SetPropertyStr(s->ctx, jce, "' + c["name"]
                   + '", JS_NULL);\n')
    out.append(
        "    if (!jce_script_js_install_math(s->ctx, jce) || !js_install_project_frame_util(s->ctx, jce)) {\n"
        "        JS_FreeValue(s->ctx, jce);\n"
        "        JS_FreeValue(s->ctx, global);\n"
        "        return false;\n"
        "    }\n"
        '    JS_SetPropertyStr(s->ctx, global, "jce", jce);\n'
        "    JS_FreeValue(s->ctx, global);\n"
        "    return true;\n"
        "}\n")
    return "".join(out)


def emit_bindings_h(man: dict) -> str:
    n = len(_js_entries(man))
    return (
        "/* jce_script_bindings_js.gen.h - GENERATED. DO NOT EDIT.\n"
        " *   python tools/scriptgen/gen_script_bindings.py --write\n"
        " */\n"
        "#ifndef JCE_SCRIPT_BINDINGS_JS_GEN_H\n"
        "#define JCE_SCRIPT_BINDINGS_JS_GEN_H\n\n"
        '#include "jce_script_js_internal.h"\n\n'
        "#define JCE_SCRIPT_JS_BINDING_COUNT " + str(n) + "\n\n"
        "/* Registration order matches script_exposure.json's expose[] order. */\n"
        "extern const char *const JCE_SCRIPT_JS_BINDING_NAMES"
        "[JCE_SCRIPT_JS_BINDING_COUNT];\n\n"
        "/* Installs the global `jce` object into s->ctx, with every generated\n"
        " * binding and then the manifest's constants.  False only when the\n"
        " * context could not allocate the object. */\n"
        "bool jce_script_js_install_bindings(JceJsScript *s);\n\n"
        "#endif /* JCE_SCRIPT_BINDINGS_JS_GEN_H */\n")


def _render_h(members: list[HostMember], man: dict) -> str:
    """Artefact.render is uniformly render(members, man); the .h needs only the
    manifest, and adapting here beats special-casing the driver."""
    return emit_bindings_h(man)


# -- Registration parity, both directions ------------------------------------

_JS_CFUNC_DEF_RE = re.compile(r'JS_CFUNC_DEF\s*\(\s*"(\w+)"')
_JS_STATIC_FN_RE = re.compile(r"^static JSValue (js_jce_\w+)\(JSContext", re.M)


class JsBackend(ScriptBackend):
    name = "js"

    def artefacts(self, members: list[HostMember], man: dict) -> list[Artefact]:
        return [Artefact(GEN_C, emit_bindings_c), Artefact(GEN_H, _render_h)]

    def validate(self, members: list[HostMember], man: dict,
                 c_text: str) -> list[str]:
        """Registration parity for the JS installer, both directions.

        Against the FRESHLY RENDERED text, not the file on disk.  Reading the
        committed artefact was tried and is wrong twice over: `--write` runs
        validate BEFORE writing, so a drift this reported could never be fixed
        by the command it told you to run; and the committed copy is already
        guaranteed equal to the rendered one by diff_artefact, so checking it
        again proves nothing new.  Rendered, this catches what diff_artefact
        structurally cannot -- an EMITTER that drops an entry, where both
        sides agree and both are wrong.

        `c_text` is jce_script.c, the LUA translation unit, and says nothing
        about this backend."""
        problems: list[str] = []
        text = emit_bindings_c(members, man)
        registered = set(_JS_CFUNC_DEF_RE.findall(text))
        named = {e["name"] for e in _js_entries(man)}
        for n in sorted(registered - named):
            problems.append('JS_CFUNC_DEF("' + n + '") has no manifest entry')
        for n in sorted(named - registered):
            problems.append(
                "manifest entry '" + n + "' is never registered in "
                "jce_script_js_install_bindings()")
        # And the other direction: a function body with no table entry is dead
        # code a script can never reach, which is the "150/151 dead" shape.
        for fn in _JS_STATIC_FN_RE.findall(text):
            script_name = fn[len("js_jce_"):]
            if script_name not in named:
                problems.append(fn + " is a JSCFunction that no manifest entry "
                                     "claims")
        return problems


BACKEND = JsBackend()
