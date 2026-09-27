// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the colours of source code. The lexer finds the strings, the comments and the words; this says what each word
// is, from the language's keywords and from what stands round the word on its line.

#include "txt_lex_internal.h"
#include "txt_syntax_internal.h"

#include "libdesktop/base.h"

#include <string.h>

// The word lists are sorted by byte, so membership is a binary search. Those of a language that ignores case are in one
// case, and are compared with ASCII case folded.

static const dd_string syn_c_control_words[] = {DD_STR("__except"), DD_STR("__finally"), DD_STR("__leave"),
                                                DD_STR("__try"),    DD_STR("break"),     DD_STR("case"),
                                                DD_STR("continue"), DD_STR("default"),   DD_STR("do"),
                                                DD_STR("else"),     DD_STR("for"),       DD_STR("goto"),
                                                DD_STR("if"),       DD_STR("return"),    DD_STR("switch"),
                                                DD_STR("while")};

static const dd_string syn_c_keyword_words[] =
	{DD_STR("_Alignas"),      DD_STR("_Alignof"),      DD_STR("_Atomic"),
     DD_STR("_BitInt"),       DD_STR("_Bool"),         DD_STR("_Complex"),
     DD_STR("_Generic"),      DD_STR("_Noreturn"),     DD_STR("_Static_assert"),
     DD_STR("_Thread_local"), DD_STR("__asm"),         DD_STR("__asm__"),
     DD_STR("__attribute__"), DD_STR("__cdecl"),       DD_STR("__declspec"),
     DD_STR("__fastcall"),    DD_STR("__forceinline"), DD_STR("__inline"),
     DD_STR("__int16"),       DD_STR("__int32"),       DD_STR("__int64"),
     DD_STR("__int8"),        DD_STR("__restrict"),    DD_STR("__stdcall"),
     DD_STR("__typeof__"),    DD_STR("__vectorcall"),  DD_STR("alignas"),
     DD_STR("alignof"),       DD_STR("asm"),           DD_STR("auto"),
     DD_STR("bool"),          DD_STR("char"),          DD_STR("const"),
     DD_STR("constexpr"),     DD_STR("dllexport"),     DD_STR("dllimport"),
     DD_STR("double"),        DD_STR("enum"),          DD_STR("extern"),
     DD_STR("false"),         DD_STR("float"),         DD_STR("inline"),
     DD_STR("int"),           DD_STR("long"),          DD_STR("nullptr"),
     DD_STR("register"),      DD_STR("restrict"),      DD_STR("short"),
     DD_STR("signed"),        DD_STR("sizeof"),        DD_STR("static"),
     DD_STR("static_assert"), DD_STR("struct"),        DD_STR("thread_local"),
     DD_STR("true"),          DD_STR("typedef"),       DD_STR("typeof"),
     DD_STR("typeof_unqual"), DD_STR("union"),         DD_STR("unsigned"),
     DD_STR("void"),          DD_STR("volatile")};

static const dd_string syn_cpp_control_words[] = {DD_STR("__except"), DD_STR("__finally"), DD_STR("__leave"),
                                                  DD_STR("__try"),    DD_STR("break"),     DD_STR("case"),
                                                  DD_STR("catch"),    DD_STR("co_await"),  DD_STR("co_return"),
                                                  DD_STR("co_yield"), DD_STR("continue"),  DD_STR("default"),
                                                  DD_STR("do"),       DD_STR("else"),      DD_STR("for"),
                                                  DD_STR("goto"),     DD_STR("if"),        DD_STR("return"),
                                                  DD_STR("switch"),   DD_STR("throw"),     DD_STR("try"),
                                                  DD_STR("while")};

static const dd_string syn_cpp_keyword_words[] = {DD_STR("_Alignas"),
                                                  DD_STR("_Alignof"),
                                                  DD_STR("_Atomic"),
                                                  DD_STR("_Bool"),
                                                  DD_STR("_Generic"),
                                                  DD_STR("_Noreturn"),
                                                  DD_STR("_Static_assert"),
                                                  DD_STR("_Thread_local"),
                                                  DD_STR("__asm"),
                                                  DD_STR("__asm__"),
                                                  DD_STR("__attribute__"),
                                                  DD_STR("__based"),
                                                  DD_STR("__cdecl"),
                                                  DD_STR("__declspec"),
                                                  DD_STR("__fastcall"),
                                                  DD_STR("__forceinline"),
                                                  DD_STR("__inline"),
                                                  DD_STR("__int16"),
                                                  DD_STR("__int32"),
                                                  DD_STR("__int64"),
                                                  DD_STR("__int8"),
                                                  DD_STR("__multiple_inheritance"),
                                                  DD_STR("__restrict"),
                                                  DD_STR("__single_inheritance"),
                                                  DD_STR("__stdcall"),
                                                  DD_STR("__typeof__"),
                                                  DD_STR("__uuidof"),
                                                  DD_STR("__vectorcall"),
                                                  DD_STR("__virtual_inheritance"),
                                                  DD_STR("alignas"),
                                                  DD_STR("alignof"),
                                                  DD_STR("and"),
                                                  DD_STR("and_eq"),
                                                  DD_STR("asm"),
                                                  DD_STR("auto"),
                                                  DD_STR("bitand"),
                                                  DD_STR("bitor"),
                                                  DD_STR("bool"),
                                                  DD_STR("char"),
                                                  DD_STR("char16_t"),
                                                  DD_STR("char32_t"),
                                                  DD_STR("char8_t"),
                                                  DD_STR("class"),
                                                  DD_STR("compl"),
                                                  DD_STR("concept"),
                                                  DD_STR("const"),
                                                  DD_STR("const_cast"),
                                                  DD_STR("consteval"),
                                                  DD_STR("constexpr"),
                                                  DD_STR("constinit"),
                                                  DD_STR("decltype"),
                                                  DD_STR("delete"),
                                                  DD_STR("dllexport"),
                                                  DD_STR("dllimport"),
                                                  DD_STR("double"),
                                                  DD_STR("dynamic_cast"),
                                                  DD_STR("enum"),
                                                  DD_STR("explicit"),
                                                  DD_STR("export"),
                                                  DD_STR("extern"),
                                                  DD_STR("false"),
                                                  DD_STR("final"),
                                                  DD_STR("float"),
                                                  DD_STR("friend"),
                                                  DD_STR("inline"),
                                                  DD_STR("int"),
                                                  DD_STR("interface"),
                                                  DD_STR("long"),
                                                  DD_STR("mutable"),
                                                  DD_STR("namespace"),
                                                  DD_STR("new"),
                                                  DD_STR("noexcept"),
                                                  DD_STR("not"),
                                                  DD_STR("not_eq"),
                                                  DD_STR("nullptr"),
                                                  DD_STR("operator"),
                                                  DD_STR("or"),
                                                  DD_STR("or_eq"),
                                                  DD_STR("override"),
                                                  DD_STR("private"),
                                                  DD_STR("protected"),
                                                  DD_STR("public"),
                                                  DD_STR("register"),
                                                  DD_STR("reinterpret_cast"),
                                                  DD_STR("requires"),
                                                  DD_STR("restrict"),
                                                  DD_STR("short"),
                                                  DD_STR("signed"),
                                                  DD_STR("sizeof"),
                                                  DD_STR("static"),
                                                  DD_STR("static_assert"),
                                                  DD_STR("static_cast"),
                                                  DD_STR("struct"),
                                                  DD_STR("template"),
                                                  DD_STR("this"),
                                                  DD_STR("thread_local"),
                                                  DD_STR("true"),
                                                  DD_STR("typedef"),
                                                  DD_STR("typeid"),
                                                  DD_STR("typename"),
                                                  DD_STR("typeof"),
                                                  DD_STR("union"),
                                                  DD_STR("unsigned"),
                                                  DD_STR("using"),
                                                  DD_STR("virtual"),
                                                  DD_STR("void"),
                                                  DD_STR("volatile"),
                                                  DD_STR("wchar_t"),
                                                  DD_STR("xor"),
                                                  DD_STR("xor_eq")};

static const dd_string syn_rust_control_words[] = {DD_STR("await"),  DD_STR("break"), DD_STR("continue"),
                                                   DD_STR("else"),   DD_STR("for"),   DD_STR("if"),
                                                   DD_STR("in"),     DD_STR("loop"),  DD_STR("match"),
                                                   DD_STR("return"), DD_STR("while"), DD_STR("yield")};

static const dd_string syn_rust_keyword_words[] =
	{DD_STR("Self"),    DD_STR("abstract"), DD_STR("as"),     DD_STR("async"),   DD_STR("become"), DD_STR("bool"),
     DD_STR("box"),     DD_STR("char"),     DD_STR("const"),  DD_STR("crate"),   DD_STR("do"),     DD_STR("dyn"),
     DD_STR("enum"),    DD_STR("extern"),   DD_STR("f32"),    DD_STR("f64"),     DD_STR("false"),  DD_STR("final"),
     DD_STR("fn"),      DD_STR("i128"),     DD_STR("i16"),    DD_STR("i32"),     DD_STR("i64"),    DD_STR("i8"),
     DD_STR("impl"),    DD_STR("isize"),    DD_STR("let"),    DD_STR("macro"),   DD_STR("mod"),    DD_STR("move"),
     DD_STR("mut"),     DD_STR("override"), DD_STR("priv"),   DD_STR("pub"),     DD_STR("ref"),    DD_STR("self"),
     DD_STR("static"),  DD_STR("str"),      DD_STR("struct"), DD_STR("super"),   DD_STR("trait"),  DD_STR("true"),
     DD_STR("try"),     DD_STR("type"),     DD_STR("typeof"), DD_STR("u128"),    DD_STR("u16"),    DD_STR("u32"),
     DD_STR("u64"),     DD_STR("u8"),       DD_STR("unsafe"), DD_STR("unsized"), DD_STR("use"),    DD_STR("usize"),
     DD_STR("virtual"), DD_STR("where")};

static const dd_string syn_csharp_control_words[] = {DD_STR("await"), DD_STR("break"),    DD_STR("case"),
                                                     DD_STR("catch"), DD_STR("continue"), DD_STR("default"),
                                                     DD_STR("do"),    DD_STR("else"),     DD_STR("finally"),
                                                     DD_STR("for"),   DD_STR("foreach"),  DD_STR("goto"),
                                                     DD_STR("if"),    DD_STR("return"),   DD_STR("switch"),
                                                     DD_STR("throw"), DD_STR("try"),      DD_STR("using"),
                                                     DD_STR("while"), DD_STR("yield")};

static const dd_string syn_csharp_keyword_words[] =
	{DD_STR("abstract"),   DD_STR("and"),      DD_STR("as"),       DD_STR("async"),     DD_STR("base"),
     DD_STR("bool"),       DD_STR("byte"),     DD_STR("char"),     DD_STR("checked"),   DD_STR("class"),
     DD_STR("const"),      DD_STR("decimal"),  DD_STR("delegate"), DD_STR("double"),    DD_STR("enum"),
     DD_STR("event"),      DD_STR("explicit"), DD_STR("extern"),   DD_STR("false"),     DD_STR("file"),
     DD_STR("fixed"),      DD_STR("float"),    DD_STR("get"),      DD_STR("global"),    DD_STR("implicit"),
     DD_STR("in"),         DD_STR("init"),     DD_STR("int"),      DD_STR("interface"), DD_STR("internal"),
     DD_STR("is"),         DD_STR("lock"),     DD_STR("long"),     DD_STR("nameof"),    DD_STR("namespace"),
     DD_STR("new"),        DD_STR("nint"),     DD_STR("not"),      DD_STR("nuint"),     DD_STR("null"),
     DD_STR("object"),     DD_STR("operator"), DD_STR("or"),       DD_STR("out"),       DD_STR("override"),
     DD_STR("params"),     DD_STR("partial"),  DD_STR("private"),  DD_STR("protected"), DD_STR("public"),
     DD_STR("readonly"),   DD_STR("record"),   DD_STR("ref"),      DD_STR("required"),  DD_STR("sbyte"),
     DD_STR("scoped"),     DD_STR("sealed"),   DD_STR("set"),      DD_STR("short"),     DD_STR("sizeof"),
     DD_STR("stackalloc"), DD_STR("static"),   DD_STR("string"),   DD_STR("struct"),    DD_STR("this"),
     DD_STR("true"),       DD_STR("typeof"),   DD_STR("uint"),     DD_STR("ulong"),     DD_STR("unchecked"),
     DD_STR("unsafe"),     DD_STR("ushort"),   DD_STR("var"),      DD_STR("virtual"),   DD_STR("void"),
     DD_STR("volatile"),   DD_STR("when"),     DD_STR("where"),    DD_STR("with")};

static const dd_string syn_js_control_words[] = {DD_STR("as"),       DD_STR("await"),   DD_STR("break"),
                                                 DD_STR("case"),     DD_STR("catch"),   DD_STR("continue"),
                                                 DD_STR("debugger"), DD_STR("default"), DD_STR("do"),
                                                 DD_STR("else"),     DD_STR("export"),  DD_STR("finally"),
                                                 DD_STR("for"),      DD_STR("from"),    DD_STR("if"),
                                                 DD_STR("import"),   DD_STR("of"),      DD_STR("return"),
                                                 DD_STR("switch"),   DD_STR("throw"),   DD_STR("try"),
                                                 DD_STR("while"),    DD_STR("with"),    DD_STR("yield")};

static const dd_string syn_js_keyword_words[] =
	{DD_STR("abstract"),   DD_STR("any"),     DD_STR("async"),       DD_STR("bigint"),     DD_STR("boolean"),
     DD_STR("class"),      DD_STR("const"),   DD_STR("constructor"), DD_STR("declare"),    DD_STR("delete"),
     DD_STR("enum"),       DD_STR("extends"), DD_STR("false"),       DD_STR("function"),   DD_STR("get"),
     DD_STR("implements"), DD_STR("in"),      DD_STR("infer"),       DD_STR("instanceof"), DD_STR("interface"),
     DD_STR("is"),         DD_STR("keyof"),   DD_STR("let"),         DD_STR("module"),     DD_STR("namespace"),
     DD_STR("never"),      DD_STR("new"),     DD_STR("null"),        DD_STR("number"),     DD_STR("object"),
     DD_STR("override"),   DD_STR("private"), DD_STR("protected"),   DD_STR("public"),     DD_STR("readonly"),
     DD_STR("satisfies"),  DD_STR("set"),     DD_STR("static"),      DD_STR("string"),     DD_STR("super"),
     DD_STR("symbol"),     DD_STR("this"),    DD_STR("true"),        DD_STR("type"),       DD_STR("typeof"),
     DD_STR("undefined"),  DD_STR("unique"),  DD_STR("unknown"),     DD_STR("var"),        DD_STR("void")};

static const dd_string syn_py_control_words[] = {DD_STR("as"),       DD_STR("await"), DD_STR("break"), DD_STR("case"),
                                                 DD_STR("continue"), DD_STR("elif"),  DD_STR("else"),  DD_STR("except"),
                                                 DD_STR("finally"),  DD_STR("for"),   DD_STR("from"),  DD_STR("if"),
                                                 DD_STR("import"),   DD_STR("match"), DD_STR("pass"),  DD_STR("raise"),
                                                 DD_STR("return"),   DD_STR("try"),   DD_STR("while"), DD_STR("with"),
                                                 DD_STR("yield")};

static const dd_string syn_py_keyword_words[] = {DD_STR("False"),  DD_STR("None"),     DD_STR("True"),  DD_STR("and"),
                                                 DD_STR("assert"), DD_STR("async"),    DD_STR("class"), DD_STR("def"),
                                                 DD_STR("del"),    DD_STR("global"),   DD_STR("in"),    DD_STR("is"),
                                                 DD_STR("lambda"), DD_STR("nonlocal"), DD_STR("not"),   DD_STR("or"),
                                                 DD_STR("type")};

static const dd_string syn_ps_control_words[] = {DD_STR("break"),   DD_STR("catch"),   DD_STR("continue"),
                                                 DD_STR("do"),      DD_STR("else"),    DD_STR("elseif"),
                                                 DD_STR("exit"),    DD_STR("finally"), DD_STR("for"),
                                                 DD_STR("foreach"), DD_STR("if"),      DD_STR("return"),
                                                 DD_STR("switch"),  DD_STR("throw"),   DD_STR("trap"),
                                                 DD_STR("try"),     DD_STR("until"),   DD_STR("while")};

static const dd_string syn_ps_keyword_words[] = {DD_STR("begin"),        DD_STR("class"),        DD_STR("data"),
                                                 DD_STR("define"),       DD_STR("dynamicparam"), DD_STR("end"),
                                                 DD_STR("enum"),         DD_STR("filter"),       DD_STR("from"),
                                                 DD_STR("function"),     DD_STR("hidden"),       DD_STR("in"),
                                                 DD_STR("inlinescript"), DD_STR("parallel"),     DD_STR("param"),
                                                 DD_STR("process"),      DD_STR("sequence"),     DD_STR("using"),
                                                 DD_STR("var"),          DD_STR("workflow")};

static const dd_string syn_go_control_words[] = {DD_STR("break"),       DD_STR("case"),   DD_STR("continue"),
                                                 DD_STR("default"),     DD_STR("defer"),  DD_STR("else"),
                                                 DD_STR("fallthrough"), DD_STR("for"),    DD_STR("go"),
                                                 DD_STR("goto"),        DD_STR("if"),     DD_STR("range"),
                                                 DD_STR("return"),      DD_STR("select"), DD_STR("switch")};

static const dd_string syn_go_keyword_words[] =
	{DD_STR("any"),       DD_STR("bool"),   DD_STR("byte"),    DD_STR("chan"),      DD_STR("complex128"),
     DD_STR("complex64"), DD_STR("const"),  DD_STR("error"),   DD_STR("false"),     DD_STR("float32"),
     DD_STR("float64"),   DD_STR("func"),   DD_STR("import"),  DD_STR("int"),       DD_STR("int16"),
     DD_STR("int32"),     DD_STR("int64"),  DD_STR("int8"),    DD_STR("interface"), DD_STR("iota"),
     DD_STR("map"),       DD_STR("nil"),    DD_STR("package"), DD_STR("rune"),      DD_STR("string"),
     DD_STR("struct"),    DD_STR("true"),   DD_STR("type"),    DD_STR("uint"),      DD_STR("uint16"),
     DD_STR("uint32"),    DD_STR("uint64"), DD_STR("uint8"),   DD_STR("uintptr"),   DD_STR("var")};

static const dd_string syn_cmake_control_words[] = {DD_STR("block"),      DD_STR("break"),       DD_STR("continue"),
                                                    DD_STR("else"),       DD_STR("elseif"),      DD_STR("endblock"),
                                                    DD_STR("endforeach"), DD_STR("endfunction"), DD_STR("endif"),
                                                    DD_STR("endmacro"),   DD_STR("endwhile"),    DD_STR("foreach"),
                                                    DD_STR("function"),   DD_STR("if"),          DD_STR("macro"),
                                                    DD_STR("return"),     DD_STR("while")};

static const dd_string syn_cmake_keyword_words[] = {DD_STR("AND"), DD_STR("FALSE"), DD_STR("NOT"), DD_STR("OFF"),
                                                    DD_STR("ON"),  DD_STR("OR"),    DD_STR("TRUE")};

static const dd_string syn_data_keyword_words[] = {DD_STR("false"), DD_STR("inf"), DD_STR("nan"), DD_STR("null"),
                                                   DD_STR("true")};

static const dd_string syn_sh_control_words[] = {DD_STR("break"), DD_STR("case"),   DD_STR("continue"), DD_STR("do"),
                                                 DD_STR("done"),  DD_STR("elif"),   DD_STR("else"),     DD_STR("esac"),
                                                 DD_STR("exit"),  DD_STR("fi"),     DD_STR("for"),      DD_STR("if"),
                                                 DD_STR("in"),    DD_STR("return"), DD_STR("select"),   DD_STR("then"),
                                                 DD_STR("until"), DD_STR("while")};

static const dd_string syn_sh_keyword_words[] = {DD_STR("alias"),    DD_STR("declare"), DD_STR("export"),
                                                 DD_STR("function"), DD_STR("local"),   DD_STR("readonly"),
                                                 DD_STR("source"),   DD_STR("time"),    DD_STR("typeset"),
                                                 DD_STR("unset")};

static const dd_string syn_sql_control_words[] = {DD_STR("begin"),    DD_STR("case"),   DD_STR("commit"),
                                                  DD_STR("else"),     DD_STR("elseif"), DD_STR("end"),
                                                  DD_STR("if"),       DD_STR("loop"),   DD_STR("return"),
                                                  DD_STR("rollback"), DD_STR("then"),   DD_STR("when"),
                                                  DD_STR("while")};

static const dd_string syn_sql_keyword_words[] = {DD_STR("add"),         DD_STR("all"),        DD_STR("alter"),
                                                  DD_STR("and"),         DD_STR("any"),        DD_STR("array"),
                                                  DD_STR("as"),          DD_STR("asc"),        DD_STR("autoincrement"),
                                                  DD_STR("between"),     DD_STR("bigint"),     DD_STR("binary"),
                                                  DD_STR("bit"),         DD_STR("blob"),       DD_STR("boolean"),
                                                  DD_STR("by"),          DD_STR("bytea"),      DD_STR("cascade"),
                                                  DD_STR("char"),        DD_STR("character"),  DD_STR("check"),
                                                  DD_STR("collate"),     DD_STR("column"),     DD_STR("conflict"),
                                                  DD_STR("constraint"),  DD_STR("create"),     DD_STR("cross"),
                                                  DD_STR("current"),     DD_STR("database"),   DD_STR("date"),
                                                  DD_STR("datetime"),    DD_STR("decimal"),    DD_STR("declare"),
                                                  DD_STR("default"),     DD_STR("deferrable"), DD_STR("delete"),
                                                  DD_STR("desc"),        DD_STR("distinct"),   DD_STR("do"),
                                                  DD_STR("double"),      DD_STR("drop"),       DD_STR("each"),
                                                  DD_STR("except"),      DD_STR("exec"),       DD_STR("execute"),
                                                  DD_STR("exists"),      DD_STR("explain"),    DD_STR("false"),
                                                  DD_STR("fetch"),       DD_STR("filter"),     DD_STR("float"),
                                                  DD_STR("following"),   DD_STR("for"),        DD_STR("foreign"),
                                                  DD_STR("from"),        DD_STR("full"),       DD_STR("function"),
                                                  DD_STR("generated"),   DD_STR("glob"),       DD_STR("go"),
                                                  DD_STR("grant"),       DD_STR("group"),      DD_STR("having"),
                                                  DD_STR("identity"),    DD_STR("ignore"),     DD_STR("in"),
                                                  DD_STR("index"),       DD_STR("inner"),      DD_STR("insert"),
                                                  DD_STR("int"),         DD_STR("integer"),    DD_STR("intersect"),
                                                  DD_STR("interval"),    DD_STR("into"),       DD_STR("is"),
                                                  DD_STR("isnull"),      DD_STR("join"),       DD_STR("json"),
                                                  DD_STR("jsonb"),       DD_STR("key"),        DD_STR("language"),
                                                  DD_STR("last"),        DD_STR("lateral"),    DD_STR("left"),
                                                  DD_STR("like"),        DD_STR("limit"),      DD_STR("materialized"),
                                                  DD_STR("merge"),       DD_STR("money"),      DD_STR("natural"),
                                                  DD_STR("nchar"),       DD_STR("not"),        DD_STR("nothing"),
                                                  DD_STR("notnull"),     DD_STR("null"),       DD_STR("nulls"),
                                                  DD_STR("numeric"),     DD_STR("nvarchar"),   DD_STR("of"),
                                                  DD_STR("offset"),      DD_STR("on"),         DD_STR("only"),
                                                  DD_STR("or"),          DD_STR("order"),      DD_STR("outer"),
                                                  DD_STR("over"),        DD_STR("partition"),  DD_STR("preceding"),
                                                  DD_STR("precision"),   DD_STR("primary"),    DD_STR("procedure"),
                                                  DD_STR("range"),       DD_STR("real"),       DD_STR("recursive"),
                                                  DD_STR("references"),  DD_STR("rename"),     DD_STR("replace"),
                                                  DD_STR("restrict"),    DD_STR("returning"),  DD_STR("returns"),
                                                  DD_STR("revoke"),      DD_STR("right"),      DD_STR("row"),
                                                  DD_STR("rows"),        DD_STR("savepoint"),  DD_STR("schema"),
                                                  DD_STR("select"),      DD_STR("sequence"),   DD_STR("serial"),
                                                  DD_STR("set"),         DD_STR("smallint"),   DD_STR("sql"),
                                                  DD_STR("table"),       DD_STR("temp"),       DD_STR("temporary"),
                                                  DD_STR("text"),        DD_STR("time"),       DD_STR("timestamp"),
                                                  DD_STR("tinyint"),     DD_STR("to"),         DD_STR("top"),
                                                  DD_STR("transaction"), DD_STR("trigger"),    DD_STR("true"),
                                                  DD_STR("truncate"),    DD_STR("type"),       DD_STR("unbounded"),
                                                  DD_STR("union"),       DD_STR("unique"),     DD_STR("unsigned"),
                                                  DD_STR("update"),      DD_STR("using"),      DD_STR("uuid"),
                                                  DD_STR("values"),      DD_STR("varchar"),    DD_STR("varying"),
                                                  DD_STR("view"),        DD_STR("virtual"),    DD_STR("where"),
                                                  DD_STR("window"),      DD_STR("with"),       DD_STR("without")};

static const dd_string syn_js_context_words[] = {DD_STR("abstract"), DD_STR("as"),        DD_STR("async"),
                                                 DD_STR("declare"),  DD_STR("from"),      DD_STR("get"),
                                                 DD_STR("infer"),    DD_STR("is"),        DD_STR("keyof"),
                                                 DD_STR("module"),   DD_STR("namespace"), DD_STR("of"),
                                                 DD_STR("override"), DD_STR("private"),   DD_STR("protected"),
                                                 DD_STR("public"),   DD_STR("readonly"),  DD_STR("satisfies"),
                                                 DD_STR("set"),      DD_STR("static"),    DD_STR("type"),
                                                 DD_STR("unique")};

static const dd_string syn_js_types_words[] = {DD_STR("any"),    DD_STR("bigint"), DD_STR("boolean"),
                                               DD_STR("never"),  DD_STR("number"), DD_STR("object"),
                                               DD_STR("string"), DD_STR("symbol"), DD_STR("unknown")};

static const dd_string syn_js_not_key_words[] = {DD_STR("class"),    DD_STR("const"), DD_STR("constructor"),
                                                 DD_STR("delete"),   DD_STR("enum"),  DD_STR("extends"),
                                                 DD_STR("function"), DD_STR("in"),    DD_STR("instanceof"),
                                                 DD_STR("let"),      DD_STR("new"),   DD_STR("typeof"),
                                                 DD_STR("var"),      DD_STR("void")};

static const dd_string syn_csharp_context_words[] = {DD_STR("and"),    DD_STR("async"),    DD_STR("file"),
                                                     DD_STR("global"), DD_STR("nint"),     DD_STR("not"),
                                                     DD_STR("nuint"),  DD_STR("or"),       DD_STR("partial"),
                                                     DD_STR("record"), DD_STR("required"), DD_STR("scoped"),
                                                     DD_STR("var"),    DD_STR("when"),     DD_STR("where")};

static const dd_string syn_std_type_words[] = {DD_STR("allocator"),
                                               DD_STR("any"),
                                               DD_STR("array"),
                                               DD_STR("atomic"),
                                               DD_STR("basic_string"),
                                               DD_STR("bitset"),
                                               DD_STR("byte"),
                                               DD_STR("deque"),
                                               DD_STR("duration"),
                                               DD_STR("error_code"),
                                               DD_STR("exception"),
                                               DD_STR("fstream"),
                                               DD_STR("function"),
                                               DD_STR("ifstream"),
                                               DD_STR("initializer_list"),
                                               DD_STR("invalid_argument"),
                                               DD_STR("istream"),
                                               DD_STR("istringstream"),
                                               DD_STR("list"),
                                               DD_STR("logic_error"),
                                               DD_STR("map"),
                                               DD_STR("multimap"),
                                               DD_STR("multiset"),
                                               DD_STR("mutex"),
                                               DD_STR("ofstream"),
                                               DD_STR("optional"),
                                               DD_STR("ostream"),
                                               DD_STR("ostringstream"),
                                               DD_STR("out_of_range"),
                                               DD_STR("pair"),
                                               DD_STR("path"),
                                               DD_STR("priority_queue"),
                                               DD_STR("queue"),
                                               DD_STR("recursive_mutex"),
                                               DD_STR("reference_wrapper"),
                                               DD_STR("regex"),
                                               DD_STR("runtime_error"),
                                               DD_STR("set"),
                                               DD_STR("shared_mutex"),
                                               DD_STR("shared_ptr"),
                                               DD_STR("span"),
                                               DD_STR("stack"),
                                               DD_STR("string"),
                                               DD_STR("string_view"),
                                               DD_STR("stringstream"),
                                               DD_STR("thread"),
                                               DD_STR("time_point"),
                                               DD_STR("tuple"),
                                               DD_STR("u16string"),
                                               DD_STR("u32string"),
                                               DD_STR("u8string"),
                                               DD_STR("unique_ptr"),
                                               DD_STR("unordered_map"),
                                               DD_STR("unordered_set"),
                                               DD_STR("variant"),
                                               DD_STR("vector"),
                                               DD_STR("weak_ptr"),
                                               DD_STR("wstring"),
                                               DD_STR("wstring_view")};

typedef struct syn_set
{
	const dd_string* words;
	size_t count;
} syn_set;

#define SYN_WORDS(name) {syn_##name##_words, sizeof syn_##name##_words / sizeof syn_##name##_words[0]}
#define SYN_SET(name) ((syn_set)SYN_WORDS(name))

// What a language's own words are.
typedef struct syn_rules
{
	syn_set control;
	syn_set keywords;
	const char* types[11];    /* the word after one of these is a type */
	const char* functions[2]; /* the word after one of these is a function */
	bool fold;                /* the case of a word is nothing */
} syn_rules;

static const syn_rules syn_languages[TXT_LANG_COUNT] = {
	[TXT_LANG_C] = {.control = SYN_WORDS(c_control),
                    .keywords = SYN_WORDS(c_keyword),
                    .types = {"struct", "union", "enum"}},
	[TXT_LANG_CPP] = {.control = SYN_WORDS(cpp_control),
                      .keywords = SYN_WORDS(cpp_keyword),
                      .types = {"class", "struct", "union", "enum", "namespace", "typename", "concept", "new",
                                "using"}},
	[TXT_LANG_RUST] = {.control = SYN_WORDS(rust_control),
                       .keywords = SYN_WORDS(rust_keyword),
                       .types = {"struct", "enum", "trait", "impl", "type", "mod", "union"},
                       .functions = {"fn"}},
	[TXT_LANG_CSHARP] = {.control = SYN_WORDS(csharp_control),
                         .keywords = SYN_WORDS(csharp_keyword),
                         .types = {"class", "struct", "record", "interface", "enum", "delegate", "namespace", "new",
                                   "is", "as"}},
	[TXT_LANG_TYPESCRIPT] = {.control = SYN_WORDS(js_control),
                             .keywords = SYN_WORDS(js_keyword),
                             .types = {"class", "interface", "type", "enum", "namespace", "extends", "implements",
                                       "new"},
                             .functions = {"function"}},
	[TXT_LANG_JAVASCRIPT] = {.control = SYN_WORDS(js_control),
                             .keywords = SYN_WORDS(js_keyword),
                             .types = {"class", "interface", "type", "enum", "namespace", "extends", "implements",
                                       "new"},
                             .functions = {"function"}},
	[TXT_LANG_PYTHON] = {.control = SYN_WORDS(py_control),
                         .keywords = SYN_WORDS(py_keyword),
                         .types = {"class"},
                         .functions = {"def"}},
	[TXT_LANG_POWERSHELL] = {.control = SYN_WORDS(ps_control),
                             .keywords = SYN_WORDS(ps_keyword),
                             .functions = {"function"},
                             .fold = true},
	[TXT_LANG_GO] = {.control = SYN_WORDS(go_control),
                     .keywords = SYN_WORDS(go_keyword),
                     .types = {"type"},
                     .functions = {"func"}},
	[TXT_LANG_CMAKE] = {.control = SYN_WORDS(cmake_control), .keywords = SYN_WORDS(cmake_keyword), .fold = true},
	[TXT_LANG_SHELL] = {.control = SYN_WORDS(sh_control), .keywords = SYN_WORDS(sh_keyword), .functions = {"function"}},
	[TXT_LANG_SQL] = {.control = SYN_WORDS(sql_control), .keywords = SYN_WORDS(sql_keyword), .fold = true},
	[TXT_LANG_JSON] = {.keywords = SYN_WORDS(data_keyword)},
	[TXT_LANG_TOML] = {.keywords = SYN_WORDS(data_keyword)},
};

typedef struct syn_runs
{
	txt_block_slice room;
	size_t count;
} syn_runs;

// Where the "<"s of a line close, 0 for one that does not: the first SYN_ANGLES from the last scan's start on. Each scan
// can run to the line's end, so a long line would take the square of its length with one for every name.
enum
{
	SYN_ANGLES = 64
};

typedef struct syn_angles
{
	size_t count;
	size_t start[SYN_ANGLES];
	size_t end[SYN_ANGLES];
} syn_angles;

// A word, and what is round it on its line.
typedef struct syn_word
{
	dd_string line;
	syn_angles* angles;
	dd_string text;
	size_t end;
	size_t next;             /* the first byte after it that is not a blank */
	uint8_t next_byte;       /* 0 at the end of the line */
	dd_string previous_word; /* the word just before, when nothing came between them but blanks */
	dd_string qualifier;     /* the word before the "::" just before */
	uint8_t before;          /* the byte that ends the token just before, 0 when it was a word or there was none */
	bool after_scope;        /* "::" just before */
	bool after_member;       /* ".", "->" or "?." just before */
	bool first;              /* nothing but comments before it */
	bool command;            /* in a shell, where a command goes */
	bool selects;            /* in a shell, after a for, a case or a select */
} syn_word;

static uint8_t syn_lower(const uint8_t c)
{
	return c >= 'A' && c <= 'Z' ? (uint8_t)(c + ('a' - 'A')) : c;
}

static bool syn_is(const dd_string text, const char* literal)
{
	return lex_bytes_are(text.p, text.len, literal);
}

// names ends with a NULL.
static bool syn_is_one_of(const dd_string word, const char* const* names)
{
	while (*names != NULL && !syn_is(word, *names))
	{
		++names;
	}
	return *names != NULL;
}

#define SYN_ONE_OF(word, ...) syn_is_one_of(word, (const char* const[]){__VA_ARGS__, NULL})

static bool syn_is_js(const txt_language language)
{
	return language == TXT_LANG_TYPESCRIPT || language == TXT_LANG_JAVASCRIPT;
}

static bool syn_is_constant_name(const dd_string word)
{
	bool letters = false;
	for (size_t i = 0; i < word.len; ++i)
	{
		if (word.p[i] >= 'a' && word.p[i] <= 'z')
		{
			return false;
		}
		letters |= word.p[i] >= 'A' && word.p[i] <= 'Z';
	}
	return letters && word.len > 1;
}

static bool syn_has(const syn_set set, const dd_string word, const bool fold)
{
	size_t lo = 0;
	size_t hi = set.count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		const dd_string entry = set.words[mid];
		const size_t n = lex_min(entry.len, word.len);
		int32_t order = 0;
		for (size_t i = 0; i < n && order == 0; ++i)
		{
			order = fold ? (int32_t)syn_lower(entry.p[i]) - syn_lower(word.p[i]) : (int32_t)entry.p[i] - word.p[i];
		}
		if (order == 0 && entry.len == word.len)
		{
			return true;
		}
		if (order < 0 || (order == 0 && entry.len < word.len))
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return false;
}

// Colours the line from pos on, until the next call.
static void syn_put(syn_runs* runs, const size_t pos, const txt_style style)
{
	if (runs->count != 0 && runs->room.p[runs->count - 1].pos == pos)
	{
		--runs->count;
	}
	if (runs->count < runs->room.len && (runs->count == 0 || runs->room.p[runs->count - 1].style != style))
	{
		runs->room.p[runs->count++] = (txt_block){.pos = pos, .style = style};
	}
}

// Whether what follows a word can only follow a keyword: a name, a string or a bracket, and never an operator.
static bool syn_leads_on(const syn_word* word)
{
	const uint8_t c = word->next_byte;
	return lex_is_word(c) || c == '"' || c == '\'' || c == '`' || c == '{' || c == '[' || c == '*' || c == '$' ||
	       c == '@' || c == '#' || (c == '(' && word->next > word->end);
}

static bool syn_js_is_name(const syn_word* word)
{
	const uint8_t c = word->next_byte;
	const uint8_t after = word->next + 1 < word->line.len ? word->line.p[word->next + 1] : 0;
	if (syn_has(SYN_SET(js_context), word->text, false))
	{
		return !syn_leads_on(word) && !(c == '(' && syn_is(word->text, "async")) && c != 0;
	}
	if (syn_has(SYN_SET(js_types), word->text, false))
	{
		return c == '.' || c == '(' || (c == '[' && after != ']') || syn_is(word->previous_word, "const") ||
		       syn_is(word->previous_word, "let") || syn_is(word->previous_word, "var");
	}
	if (syn_is(word->text, "constructor"))
	{
		return c != '(';
	}
	// The key of an object: { class: "x", if: 1 }.
	return c == ':' && !syn_is(word->text, "default") &&
	       (syn_has(SYN_SET(js_not_key), word->text, false) || syn_has(SYN_SET(js_control), word->text, false));
}

static bool syn_csharp_is_name(const syn_word* word)
{
	const uint8_t c = word->next_byte;
	const uint8_t after = word->next + 1 < word->line.len ? word->line.p[word->next + 1] : 0;
	if (syn_is(word->text, "get") || syn_is(word->text, "set") || syn_is(word->text, "init"))
	{
		return c != 0 && c != ';' && c != '{' && !(c == '=' && after == '>');
	}
	if (syn_is(word->text, "with"))
	{
		return c != 0 && c != '{';
	}
	if (syn_is(word->text, "global"))
	{
		return c != ':' && !syn_leads_on(word);
	}
	return syn_has(SYN_SET(csharp_context), word->text, false) && c != 0 && !syn_leads_on(word) &&
	       !(c == '(' && (syn_is(word->text, "async") || syn_is(word->text, "var")));
}

// Python's match, case and type are names, but for a statement that starts with one: "match x:", "match = x".
static bool syn_python_is_name(const syn_word* word)
{
	if (!syn_is(word->text, "match") && !syn_is(word->text, "case") && !syn_is(word->text, "type"))
	{
		return false;
	}
	const uint8_t c = word->next_byte;
	return !word->first || word->next == word->end ||
	       !(lex_is_word(c) || c == '"' || c == '\'' || c == '(' || c == '[' || c == '{' || c == '-');
}

// Whether a word that a language keeps is only a name where this one stands.
static bool syn_is_name(const txt_language language, const syn_word* word)
{
	if (word->after_member)
	{
		return !(language == TXT_LANG_RUST && syn_is(word->text, "await")) &&
		       !(language == TXT_LANG_CPP && (syn_is(word->text, "template") || syn_is(word->text, "operator")));
	}
	if (syn_is_js(language))
	{
		return syn_js_is_name(word);
	}
	if (language == TXT_LANG_CSHARP)
	{
		return syn_csharp_is_name(word);
	}
	if (language == TXT_LANG_PYTHON)
	{
		return syn_python_is_name(word);
	}
	if (language == TXT_LANG_CMAKE)
	{
		// The control commands are commands only before their bracket; the operators have only one case.
		return syn_has(SYN_SET(cmake_control), word->text, true) ? !word->first || word->next_byte != '('
		                                                         : !syn_is_constant_name(word->text);
	}
	return language == TXT_LANG_SHELL && !word->command && !(word->selects && syn_is(word->text, "in"));
}

// The style of a keyword of the language, or TXT_STYLE_NORMAL_TEXT.
static txt_style syn_keyword(const txt_language language, const dd_string word)
{
	const syn_rules* rules = &syn_languages[language];
	return syn_has(rules->control, word, rules->fold)    ? TXT_STYLE_CODE_CONTROL
	       : syn_has(rules->keywords, word, rules->fold) ? TXT_STYLE_CODE_KEYWORD
	                                                     : TXT_STYLE_NORMAL_TEXT;
}

static bool syn_is_camel_case(const dd_string word)
{
	return word.len > 1 && word.p[0] >= 'A' && word.p[0] <= 'Z' && !syn_is_constant_name(word);
}

// Past the ">" that closes the type arguments at i, or 0 when "<" there is an operator: "i<n".
static size_t syn_type_arguments_end(const dd_string line, const size_t i, syn_angles* angles)
{
	for (size_t k = 0; k < angles->count; ++k)
	{
		if (angles->start[k] == i)
		{
			return angles->end[k];
		}
	}
	angles->count = 0;
	uint8_t open[SYN_ANGLES]; // which angle is open at each depth, SYN_ANGLES for one past those kept
	size_t depth = 0;
	for (size_t at = i; at < line.len; ++at)
	{
		const uint8_t c = line.p[at];
		if (c == '<')
		{
			if (depth < SYN_ANGLES)
			{
				open[depth] = (uint8_t)angles->count;
			}
			if (angles->count < SYN_ANGLES)
			{
				angles->start[angles->count] = at;
				angles->end[angles->count++] = 0;
			}
			++depth;
		}
		else if (c == '>' && line.p[at - 1] != '=' && line.p[at - 1] != '-')
		{
			--depth;
			if (depth < SYN_ANGLES && open[depth] < SYN_ANGLES)
			{
				angles->end[open[depth]] = at + 1;
			}
			if (depth == 0)
			{
				return at + 1;
			}
		}
		else if (c == ';' || c == '"' || (c == '|' && line.p[at - 1] == '|') || (c == '&' && line.p[at - 1] == '&'))
		{
			break;
		}
	}
	return 0;
}

// Whether a word stands where a C declaration puts its type: before a name, or before the * or & of one - "T* p".
static bool syn_declares(const txt_language language, const syn_word* word)
{
	const dd_string line = word->line;
	size_t at = word->next;
	if (at == word->end)
	{
		while (at < line.len && (line.p[at] == '*' || line.p[at] == '&'))
		{
			++at;
		}
		if (at == word->end)
		{
			return false;
		}
	}
	while (at < line.len && lex_is_blank(line.p[at]))
	{
		++at;
	}
	size_t end = at;
	while (end < line.len && lex_is_word(line.p[end]))
	{
		++end;
	}
	const dd_string name = {line.p + at, end - at};
	return end != at && !lex_is_digit(line.p[at]) && syn_keyword(language, name) == TXT_STYLE_NORMAL_TEXT;
}

// What a word that is no keyword is: a call is a function, a name before "::" or after class a type, one in a
// declaration's place a type, an ALL_CAPS name a constant, and any other a name.
static txt_style syn_code_name(const txt_language language, const syn_word* word)
{
	const bool c_family = language == TXT_LANG_C || language == TXT_LANG_CPP;
	const uint8_t next = word->next_byte;
	const uint8_t after = word->next + 1 < word->line.len ? word->line.p[word->next + 1] : 0;
	const bool touches = word->next == word->end;
	if (syn_is_one_of(word->previous_word, syn_languages[language].types))
	{
		return TXT_STYLE_CODE_TYPE;
	}
	if (syn_is_one_of(word->previous_word, syn_languages[language].functions))
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (syn_is_constant_name(word->text))
	{
		return TXT_STYLE_CODE_CONSTANT;
	}
	// std::string(...) is still the type, constructed.
	const bool standard = language == TXT_LANG_CPP && word->after_scope && syn_is(word->qualifier, "std") &&
	                      syn_has(SYN_SET(std_type), word->text, false);
	if (standard)
	{
		return TXT_STYLE_CODE_TYPE;
	}
	if (next == '(')
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	// A Rust macro is called with a bang.
	if (language == TXT_LANG_RUST && next == '!' && touches && (after == '(' || after == '[' || after == '{'))
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (language == TXT_LANG_PYTHON && word->before == '@')
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	if (next == ':' && after == ':')
	{
		return TXT_STYLE_CODE_TYPE;
	}
	if (next == '<' && touches && language != TXT_LANG_C && language != TXT_LANG_PYTHON && language != TXT_LANG_GO)
	{
		const size_t end = syn_type_arguments_end(word->line, word->next, word->angles);
		if (end != 0)
		{
			const bool called = end < word->line.len && word->line.p[end] == '(';
			const bool constructs = language == TXT_LANG_CPP && syn_is_camel_case(word->text);
			return called && !constructs ? TXT_STYLE_CODE_FUNCTION : TXT_STYLE_CODE_TYPE;
		}
	}
	if (c_family)
	{
		const size_t len = word->text.len;
		if ((len > 2 && lex_bytes_are(word->text.p + len - 2, 2, "_t")) ||
		    (word->after_scope && next == '{' && touches) || (!word->after_member && syn_declares(language, word)))
		{
			return TXT_STYLE_CODE_TYPE;
		}
	}
	return syn_is_camel_case(word->text) ? TXT_STYLE_CODE_TYPE : TXT_STYLE_CODE_IDENTIFIER;
}

static txt_style syn_powershell_name(const syn_word* word)
{
	if (word->before == '[')
	{
		return TXT_STYLE_CODE_TYPE;
	}
	// Verb-Noun is a command, whatever it is spelled with.
	const bool command = memchr(word->text.p, '-', word->text.len) != NULL ||
	                     (word->next_byte == '(' && word->next == word->end) || syn_is(word->previous_word, "function");
	return command ? TXT_STYLE_CODE_FUNCTION : TXT_STYLE_NORMAL_TEXT;
}

static txt_style syn_shell_name(const syn_word* word)
{
	const uint8_t next = word->next_byte;
	if ((next == '(' && word->next + 1 < word->line.len && word->line.p[word->next + 1] == ')') ||
	    syn_is(word->previous_word, "function"))
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	return next == '=' && word->next == word->end ? TXT_STYLE_CODE_IDENTIFIER : TXT_STYLE_NORMAL_TEXT;
}

// A word of a style sheet: an at-rule, a selector's name, or, when in_value is set, what a property is given.
static txt_style syn_css_word(const syn_word* word, const bool in_value, const bool in_rule)
{
	if (word->text.p[0] == '@' || word->before == '!')
	{
		return TXT_STYLE_CODE_KEYWORD;
	}
	if (word->next_byte == '(' && word->next == word->end)
	{
		return TXT_STYLE_CODE_FUNCTION;
	}
	return in_value || in_rule ? TXT_STYLE_NORMAL_TEXT : TXT_STYLE_CODE_TYPE;
}

static txt_style syn_word_style(const txt_language language, const syn_word* word)
{
	const txt_style keyword = syn_keyword(language, word->text);
	if (keyword != TXT_STYLE_NORMAL_TEXT && !syn_is_name(language, word))
	{
		return keyword;
	}
	if (language == TXT_LANG_JSON || language == TXT_LANG_TOML)
	{
		return TXT_STYLE_NORMAL_TEXT;
	}
	if (language == TXT_LANG_YAML)
	{
		// The lexer names a word only where YAML reads one: true, no, ~.
		return TXT_STYLE_CODE_KEYWORD;
	}
	if (language == TXT_LANG_POWERSHELL)
	{
		return syn_powershell_name(word);
	}
	if (language == TXT_LANG_SHELL)
	{
		return syn_shell_name(word);
	}
	if (language == TXT_LANG_CMAKE)
	{
		return word->first && word->next_byte == '(' ? TXT_STYLE_CODE_FUNCTION
		       : syn_is_constant_name(word->text)    ? TXT_STYLE_CODE_CONSTANT
		                                             : TXT_STYLE_NORMAL_TEXT;
	}
	if (language == TXT_LANG_SQL)
	{
		return word->next_byte == '(' ? TXT_STYLE_CODE_FUNCTION : TXT_STYLE_CODE_IDENTIFIER;
	}
	return syn_code_name(language, word);
}

// A string, with its escapes: each is the byte that starts it and the whole of the character after it.
static void syn_put_string(syn_runs* runs, const dd_string line, const txt_token* token)
{
	const size_t end = token->offset + token->length;
	syn_put(runs, token->offset, TXT_STYLE_CODE_STRING);
	if (token->escape == 0)
	{
		return;
	}
	for (size_t i = token->offset; i + 1 < end;)
	{
		if (line.p[i] != token->escape)
		{
			++i;
			continue;
		}
		syn_put(runs, i, TXT_STYLE_CODE_ESCAPE);
		i += 2;
		while (i < end && (line.p[i] & 0xC0) == 0x80)
		{
			++i;
		}
		if (i < end)
		{
			syn_put(runs, i, TXT_STYLE_CODE_STRING);
		}
	}
}

static txt_style syn_token_style(const txt_token_kind kind)
{
	switch (kind)
	{
	case TXT_TOKEN_NUMBER: return TXT_STYLE_CODE_NUMBER;
	case TXT_TOKEN_STRING:
	case TXT_TOKEN_CHARACTER:
	case TXT_TOKEN_REGEX: return TXT_STYLE_CODE_STRING;
	case TXT_TOKEN_COMMENT: return TXT_STYLE_CODE_COMMENT;
	case TXT_TOKEN_HOLE: return TXT_STYLE_CODE_ESCAPE;
	case TXT_TOKEN_LABEL:
	case TXT_TOKEN_TAG: return TXT_STYLE_CODE_KEYWORD;
	case TXT_TOKEN_VARIABLE:
	case TXT_TOKEN_KEY: return TXT_STYLE_CODE_IDENTIFIER;
	case TXT_TOKEN_END:
	case TXT_TOKEN_WORD:
	case TXT_TOKEN_PUNCT:
	case TXT_TOKEN_TEXT: break;
	}
	return TXT_STYLE_NORMAL_TEXT;
}

// Where a line stands in a preprocessor directive.
typedef enum syn_directive
{
	SYN_DIRECTIVE_NONE,
	SYN_DIRECTIVE_NAME,  /* its "#" read, and its name to come */
	SYN_DIRECTIVE_MACRO, /* its name read, and the macro it names to come */
	SYN_DIRECTIVE_CODE,
	SYN_DIRECTIVE_WORDS, /* what it says is not code: a pragma, an error, a region */
} syn_directive;

static syn_directive syn_directive_after(const txt_language language, const dd_string name)
{
	if (SYN_ONE_OF(name, "define", "undef", "ifdef", "ifndef", "elifdef", "elifndef"))
	{
		return SYN_DIRECTIVE_MACRO;
	}
	const bool words = language == TXT_LANG_CSHARP ? !SYN_ONE_OF(name, "if", "elif")
	                                               : SYN_ONE_OF(name, "pragma", "error", "warning", "line");
	return words ? SYN_DIRECTIVE_WORDS : SYN_DIRECTIVE_CODE;
}

static txt_style syn_directive_word(syn_directive* directive, const txt_language language, const syn_word* word)
{
	switch (*directive)
	{
	case SYN_DIRECTIVE_NAME: *directive = syn_directive_after(language, word->text); return TXT_STYLE_CODE_PREPROCESSOR;
	case SYN_DIRECTIVE_MACRO: *directive = SYN_DIRECTIVE_CODE; return TXT_STYLE_CODE_CONSTANT;
	case SYN_DIRECTIVE_WORDS: return TXT_STYLE_CODE_PREPROCESSOR;
	case SYN_DIRECTIVE_CODE:
		if (syn_is(word->text, "defined"))
		{
			return TXT_STYLE_CODE_KEYWORD;
		}
		break;
	case SYN_DIRECTIVE_NONE: break;
	}
	return syn_word_style(language, word);
}

// Puts what a token means for the word after it.
static void syn_follow(syn_word* word, const txt_token* token, const dd_string text)
{
	const dd_string previous = word->previous_word;
	const bool is_word = token->kind == TXT_TOKEN_WORD;
	const bool is_punct = token->kind == TXT_TOKEN_PUNCT;
	word->previous_word = is_word ? text : (dd_string){NULL, 0};
	word->after_scope = is_punct && syn_is(text, "::");
	word->qualifier = word->after_scope ? previous : (dd_string){NULL, 0};
	word->after_member = is_punct && (syn_is(text, ".") || syn_is(text, "->") || syn_is(text, "?."));
	word->before = is_punct ? text.p[text.len - 1] : 0;
	word->command = is_punct ? strchr(";|&({)!", text.p[0]) != NULL
	                         : is_word && word->command &&
	                               SYN_ONE_OF(text, "then", "do", "else", "elif", "if", "while", "until", "time");
	word->selects |= is_word && SYN_ONE_OF(text, "for", "case", "select");
	word->first = false;
}

uint64_t txt_highlight_code(const txt_language language, const uint64_t cookie, const dd_string line,
                            const txt_block_slice room, size_t* count)
{
	syn_runs runs = {.room = room, .count = 0};
	if (line.len != 0)
	{
		syn_put(&runs, 0, TXT_STYLE_NORMAL_TEXT);
	}
	txt_lexer lexer;
	txt_token token;
	txt_lex_init(&lexer, language, cookie, line);
	syn_angles angles;
	angles.count = 0;
	syn_word word = {.line = line, .angles = &angles, .first = true, .command = true};
	syn_directive directive = SYN_DIRECTIVE_NONE;
	bool in_rule = false;
	while (txt_lex_next(&lexer, &token))
	{
		// The words of a comment, and a caller who asks for the cookie alone, need no more than this.
		if (token.kind == TXT_TOKEN_COMMENT || room.len == 0)
		{
			syn_put(&runs, token.offset, TXT_STYLE_CODE_COMMENT);
			continue;
		}
		const uint64_t embed = language == TXT_LANG_HTML ? lexer.state >> LEX_EMBED_SHIFT : 0;
		const txt_language spoken = embed == LEX_EMBED_SCRIPT  ? TXT_LANG_JAVASCRIPT
		                            : embed == LEX_EMBED_STYLE ? TXT_LANG_CSS
		                                                       : language;
		const dd_string text = txt_token_text(line, &token);
		if (token.kind == TXT_TOKEN_STRING || token.kind == TXT_TOKEN_CHARACTER)
		{
			syn_put_string(&runs, line, &token);
		}
		else if (token.kind == TXT_TOKEN_WORD)
		{
			word.text = text;
			word.end = token.offset + token.length;
			word.next = word.end;
			while (word.next < line.len && lex_is_blank(line.p[word.next]))
			{
				++word.next;
			}
			word.next_byte = word.next < line.len ? line.p[word.next] : 0;
			in_rule |= spoken == TXT_LANG_CSS && text.p[0] == '@';
			syn_put(&runs, token.offset,
			        spoken == TXT_LANG_CSS ? syn_css_word(&word, (lexer.state & LEX_VALUE) != 0, in_rule)
			                               : syn_directive_word(&directive, spoken, &word));
		}
		else if (token.in_directive && word.first && syn_is(text, "#") && (cookie & LEX_DIRECTIVE) == 0)
		{
			directive = SYN_DIRECTIVE_NAME;
			syn_put(&runs, token.offset, TXT_STYLE_CODE_PREPROCESSOR);
		}
		else
		{
			const bool words = directive == SYN_DIRECTIVE_WORDS || (token.in_directive && token.kind == TXT_TOKEN_TEXT);
			syn_put(&runs, token.offset, words ? TXT_STYLE_CODE_PREPROCESSOR : syn_token_style(token.kind));
		}
		syn_follow(&word, &token, text);
	}
	*count = runs.count;
	return txt_lex_state(&lexer);
}
