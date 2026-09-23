// test/unit_test_main.cpp
// 轻量级 C++ 单元测试（无需第三方框架）
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#include "core/Value.hpp"
#include "core/Object.hpp"
#include "core/Opcode.hpp"
#include "core/Dictionary.hpp"
#include "cache/InlineCache.hpp"
#include "ir/ir.hpp"
#include "ir/ir_verifier.hpp"
#include "compiler/Lexer.hpp"

// ============================================================================
// 极简测试框架
// ============================================================================
static int g_total = 0, g_passed = 0, g_failed = 0;
static std::vector<std::string> g_failures;

static void CHECK(bool cond, const char* group, const char* name, int line, const char* expr) {
    g_total++;
    if (cond) {
        g_passed++;
        printf("  [PASS] %s\n", name);
    } else {
        g_failed++;
        char buf[512];
        snprintf(buf, sizeof(buf), "[%s] %s : %s (line %d)", group, name, expr, line);
        g_failures.push_back(buf);
        printf("  [FAIL] %s (line %d)\n", name, line);
    }
}

#define CK(cond, grp, name, line, expr) CHECK(cond, grp, name, line, expr)

// ============================================================================
// 1. Value 测试
// ============================================================================
static void test_value() {
    const char* G = "Value";

    CK(Value::fromNil().isNil(), G, "fromNil isNil", __LINE__, "isNil()");
    CK(!Value::fromNil().isInt(), G, "fromNil !isInt", __LINE__, "!isInt()");
    CK(!Value::fromNil().isFloat(), G, "fromNil !isFloat", __LINE__, "!isFloat()");
    CK(!Value::fromNil().isBool(), G, "fromNil !isBool", __LINE__, "!isBool()");
    CK(!Value::fromNil().isObject(), G, "fromNil !isObject", __LINE__, "!isObject()");
    CK(Value::fromInt(42).isInt(), G, "fromInt isInt", __LINE__, "isInt()");
    CK(Value::fromInt(42).getInt() == 42, G, "fromInt value", __LINE__, "getInt()==42");
    CK(Value::fromInt(-100).getInt() == -100, G, "fromInt negative", __LINE__, "getInt()==-100");
    CK(Value::fromInt(0).getInt() == 0, G, "fromInt zero", __LINE__, "getInt()==0");
    CK(Value::fromInt(9223372036854775807LL).getInt() == 9223372036854775807LL, G, "fromInt INT64_MAX", __LINE__, "getInt()==INT64_MAX");
    CK(Value::fromFloat(3.14).isFloat(), G, "fromFloat isFloat", __LINE__, "isFloat()");
    CK(std::abs(Value::fromFloat(3.14).getFloat() - 3.14) < 1e-10, G, "fromFloat value", __LINE__, "getFloat()≈3.14");
    CK(std::abs(Value::fromFloat(-2.5).getFloat() + 2.5) < 1e-10, G, "fromFloat negative", __LINE__, "getFloat()≈-2.5");
    CK(Value::fromFloat(0.0).getFloat() == 0.0, G, "fromFloat zero", __LINE__, "getFloat()==0");
    CK(Value::fromBool(true).isBool() && Value::fromBool(true).getBool(), G, "fromBool true", __LINE__, "getBool()==true");
    CK(Value::fromBool(false).isBool() && !Value::fromBool(false).getBool(), G, "fromBool false", __LINE__, "getBool()==false");
    { int dummy = 99; CK(Value::fromObject(&dummy).getObject() == &dummy, G, "fromObject ptr", __LINE__, "getObject()==&dummy"); }
    CK(Value::fromObject(nullptr).getObject() == nullptr, G, "fromObject nullptr", __LINE__, "getObject()==nullptr");
    CK(Value().isNil(), G, "default ctor NIL", __LINE__, "Value().isNil()");
    CK(!Value::fromNil().isTrue(), G, "isTrue nil=false", __LINE__, "!isTrue()");
    CK(!Value::fromBool(false).isTrue(), G, "isTrue false=false", __LINE__, "!isTrue()");
    CK(Value::fromBool(true).isTrue(), G, "isTrue true=true", __LINE__, "isTrue()");
    CK(!Value::fromInt(0).isTrue(), G, "isTrue 0=false", __LINE__, "!isTrue()");
    CK(Value::fromInt(1).isTrue(), G, "isTrue 1=true", __LINE__, "isTrue()");
    CK(Value::fromInt(-1).isTrue(), G, "isTrue -1=true", __LINE__, "isTrue()");
    CK(!Value::fromFloat(0.0).isTrue(), G, "isTrue 0.0=false", __LINE__, "!isTrue()");
    CK(Value::fromFloat(0.1).isTrue(), G, "isTrue 0.1=true", __LINE__, "isTrue()");
    CK(!Value::fromObject(nullptr).isTrue(), G, "isTrue nullptr=false", __LINE__, "!isTrue()");
    { int dummy; CK(Value::fromObject(&dummy).isTrue(), G, "isTrue obj=true", __LINE__, "isTrue()"); }
    CK(Value::fromNil() == Value::fromNil(), G, "eq nil==nil", __LINE__, "nil==nil");
    CK(Value::fromInt(42) == Value::fromInt(42), G, "eq int==int", __LINE__, "42==42");
    CK(Value::fromInt(1) != Value::fromInt(2), G, "ne int!=int", __LINE__, "1!=2");
    CK(Value::fromFloat(1.5) == Value::fromFloat(1.5), G, "eq float==float", __LINE__, "1.5==1.5");
    CK(Value::fromBool(true) == Value::fromBool(true), G, "eq bool==bool", __LINE__, "true==true");
    CK(Value::fromInt(0) != Value::fromBool(false), G, "ne int!=bool", __LINE__, "0!=false");
    CK(Value::fromNil() != Value::fromInt(0), G, "ne nil!=int", __LINE__, "nil!=0");
    CK(strcmp(Value::fromNil().typeName(), "nil") == 0, G, "typeName nil", __LINE__, "typeName==nil");
    CK(strcmp(Value::fromInt(0).typeName(), "int") == 0, G, "typeName int", __LINE__, "typeName==int");
    CK(strcmp(Value::fromFloat(0).typeName(), "float") == 0, G, "typeName float", __LINE__, "typeName==float");
    CK(strcmp(Value::fromBool(true).typeName(), "bool") == 0, G, "typeName bool", __LINE__, "typeName==bool");
}

// ============================================================================
// 2. MapObject 测试
// ============================================================================
static void test_map() {
    const char* G = "MapObject";

    { MapObject* m = MapObject::create();
      CK(m != nullptr, G, "create default", __LINE__, "m!=nullptr");
      CK(m->entry_count == 0, G, "create 0 entries", __LINE__, "entry_count==0");
      CK(m->bucket_count == 16, G, "create 16 buckets", __LINE__, "bucket_count==16");
      CK(m->type == ObjectType::MAP, G, "create type MAP", __LINE__, "type==MAP");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create(32);
      CK(m->bucket_count == 32, G, "create 32 buckets", __LINE__, "bucket_count==32");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(10));
      CK(m->get("x").isInt(), G, "set+get isInt", __LINE__, "isInt()");
      CK(m->get("x").getInt() == 10, G, "set+get value", __LINE__, "getInt()==10");
      CK(m->get("missing").isNil(), G, "get missing nil", __LINE__, "isNil()");
      m->set("x", Value::fromInt(2));
      CK(m->get("x").getInt() == 2, G, "set overwrite", __LINE__, "getInt()==2");
      m->set("key", Value::fromInt(1));
      CK(m->has("key"), G, "has key", __LINE__, "has()");
      CK(!m->has("no"), G, "has missing", __LINE__, "!has()");
      m->set("a", Value::fromInt(1));
      m->set("b", Value::fromInt(2));
      m->set("c", Value::fromInt(3));
      CK(m->entry_count == 5, G, "5 entries", __LINE__, "entry_count==5");
      CK(m->get("a").getInt() == 1, G, "get a", __LINE__, "getInt()==1");
      CK(m->get("b").getInt() == 2, G, "get b", __LINE__, "getInt()==2");
      CK(m->get("c").getInt() == 3, G, "get c", __LINE__, "getInt()==3");
      delete[] reinterpret_cast<char*>(m); }
    { CK(MapObject::hashKey("hello") == MapObject::hashKey("hello"), G, "hashKey consistency", __LINE__, "h1==h2"); }

    { CK(MapObject::hashKey("abc") != MapObject::hashKey("xyz"), G, "hashKey different", __LINE__, "h1!=h2"); }

    { CK(MapObject::bucketIndex("test", 16) < 16, G, "bucketIndex range", __LINE__, "idx<16"); }
    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(42));
      Value* slot = m->getSlot("x");
      CK(slot != nullptr, G, "getSlot found", __LINE__, "slot!=nullptr");
      CK(slot->getInt() == 42, G, "getSlot value", __LINE__, "getInt()==42");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      Value* slot = m->getSlot("new");
      CK(slot != nullptr, G, "getSlot new entry", __LINE__, "slot!=nullptr");
      CK(slot->isNil(), G, "getSlot new nil", __LINE__, "isNil()");
      CK(m->entry_count == 1, G, "getSlot inc count", __LINE__, "entry_count==1");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(1));
      const MapObject* cm = m;
      CK(cm->getSlot("missing") == nullptr, G, "const getSlot missing", __LINE__, "nullptr");
      const Value* slot = cm->getSlot("x");
      CK(slot != nullptr, G, "const getSlot found", __LINE__, "slot!=nullptr");
      CK(slot->getInt() == 1, G, "const getSlot value", __LINE__, "getInt()==1");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("z", Value::fromInt(99));
      uint32_t hint = MapObject::hashKey("z");
      Value* v = m->getByHash("z", hint);
      CK(v != nullptr, G, "getByHash found", __LINE__, "v!=nullptr");
      CK(v->getInt() == 99, G, "getByHash value", __LINE__, "getInt()==99");
      CK(m->getByHash("no", MapObject::hashKey("no")) == nullptr, G, "getByHash miss", __LINE__, "nullptr");
      m->set("pi", Value::fromFloat(3.14));
      CK(m->get("pi").isFloat(), G, "set float", __LINE__, "isFloat()");
      m->set("flag", Value::fromBool(true));
      CK(m->get("flag").getBool(), G, "set bool", __LINE__, "getBool()");
      m->set("nil", Value::fromNil());
      CK(m->get("nil").isNil(), G, "set nil", __LINE__, "isNil()");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create(4);
      for (int i = 0; i < 100; i++) {
          std::string key = "key_" + std::to_string(i);
          m->set(key.c_str(), Value::fromInt(i));
      }
      CK(m->entry_count == 100, G, "stress 100 entries", __LINE__, "entry_count==100");
      bool allOk = true;
      for (int i = 0; i < 100; i++) {
          std::string key = "key_" + std::to_string(i);
          if (m->get(key.c_str()).getInt() != i) { allOk = false; break; }
      }
      CK(allOk, G, "stress all values", __LINE__, "all values correct");
      delete[] reinterpret_cast<char*>(m); }
}

// ============================================================================
// 3. ArrayObject 测试
// ============================================================================
static void test_array() {
    const char* G = "ArrayObject";

    { ArrayObject* a = ArrayObject::create(5);
      CK(a != nullptr, G, "create", __LINE__, "a!=nullptr");
      CK(a->capacity == 5, G, "capacity", __LINE__, "capacity==5");
      CK(a->type == ObjectType::ARRAY, G, "type", __LINE__, "type==ARRAY");
      delete[] reinterpret_cast<char*>(a); }

    { ArrayObject* a = ArrayObject::create(3);
      CK(a->get(0).isNil(), G, "empty slot nil", __LINE__, "isNil()");
      a->set(0, Value::fromInt(10));
      a->set(1, Value::fromInt(20));
      a->set(2, Value::fromInt(30));
      CK(a->get(0).getInt() == 10, G, "get 0", __LINE__, "10");
      CK(a->get(1).getInt() == 20, G, "get 1", __LINE__, "20");
      CK(a->get(2).getInt() == 30, G, "get 2", __LINE__, "30");
      delete[] reinterpret_cast<char*>(a); }

    { ArrayObject* a = ArrayObject::create(2);
      a->set(5, Value::fromInt(99));
      CK(a->get(5).isNil(), G, "set OOR ignored", __LINE__, "isNil()");
      CK(a->get(100).isNil(), G, "get OOR nil", __LINE__, "isNil()");
      a->set(0, Value::fromInt(1));
      a->set(0, Value::fromInt(2));
      CK(a->get(0).getInt() == 2, G, "set overwrite", __LINE__, "2");
      delete[] reinterpret_cast<char*>(a); }

    { ArrayObject* a = ArrayObject::create(4);
      a->set(0, Value::fromInt(1));
      a->set(1, Value::fromFloat(2.5));
      a->set(2, Value::fromBool(true));
      a->set(3, Value::fromNil());
      CK(a->get(0).isInt(), G, "type int", __LINE__, "isInt()");
      CK(a->get(1).isFloat(), G, "type float", __LINE__, "isFloat()");
      CK(a->get(2).isBool(), G, "type bool", __LINE__, "isBool()");
      CK(a->get(3).isNil(), G, "type nil", __LINE__, "isNil()");
      delete[] reinterpret_cast<char*>(a); }

    { ArrayObject* a = ArrayObject::create(0);
      CK(a->capacity == 0, G, "zero capacity", __LINE__, "capacity==0");
      delete[] reinterpret_cast<char*>(a); }
}

// ============================================================================
// 4. StringObject 测试
// ============================================================================
static void test_string() {
    const char* G = "StringObject";

    { StringObject* s = StringObject::create("hello");
      CK(s != nullptr, G, "create", __LINE__, "s!=nullptr");
      CK(s->type == ObjectType::STRING, G, "type", __LINE__, "type==STRING");
      CK(s->length == 5, G, "length", __LINE__, "length==5");
      CK(strcmp(s->c_str(), "hello") == 0, G, "c_str", __LINE__, "c_str==hello");
      delete[] reinterpret_cast<char*>(s); }

    { StringObject* s = StringObject::create("hello world", 5);
      CK(s->length == 5, G, "create with len", __LINE__, "length==5");
      CK(strcmp(s->c_str(), "hello") == 0, G, "create with len c_str", __LINE__, "c_str==hello");
      delete[] reinterpret_cast<char*>(s); }

    { StringObject* s = StringObject::create("");
      CK(s->length == 0, G, "empty string", __LINE__, "length==0");
      CK(strcmp(s->c_str(), "") == 0, G, "empty c_str", __LINE__, "c_str==\"\"");
      delete[] reinterpret_cast<char*>(s); }

    { StringObject* s = StringObject::create("test");
      std::string cppstr = s->str();
      CK(cppstr == "test", G, "str()", __LINE__, "str()==test");
      delete[] reinterpret_cast<char*>(s); }

    { StringObject* s = StringObject::create("line1\nline2\ttab");
      CK(s->length == 15, G, "special chars length", __LINE__, "length==15");
      CK(strstr(s->c_str(), "\n") != nullptr, G, "has newline", __LINE__, "strstr(\\n)");
      delete[] reinterpret_cast<char*>(s); }
}

// ============================================================================
// 5. FunctionObject / ClosureObject 测试
// ============================================================================
static void test_function_closure() {
    const char* G = "FunctionObject";

    { FunctionObject* f = FunctionObject::create("add", 2);
      CK(f != nullptr, G, "create", __LINE__, "f!=nullptr");
      CK(f->type == ObjectType::FUNCTION, G, "type", __LINE__, "type==FUNCTION");
      CK(f->arity == 2, G, "arity", __LINE__, "arity==2");
      CK(strcmp(f->name, "add") == 0, G, "name", __LINE__, "name==add");
      CK(f->bytecode == nullptr, G, "bytecode null", __LINE__, "bytecode==nullptr");
      delete f; }

    { std::string long_name(50, 'A');
      FunctionObject* f = FunctionObject::create(long_name.c_str(), 0);
      CK(strlen(f->name) == 31, G, "name truncated", __LINE__, "strlen==31");
      delete f; }

    G = "ClosureObject";

    { FunctionObject* fn = FunctionObject::create("inner", 1);
      ClosureObject* c = ClosureObject::create(fn);
      CK(c != nullptr, G, "create", __LINE__, "c!=nullptr");
      CK(c->type == ObjectType::CLOSURE, G, "type", __LINE__, "type==CLOSURE");
      CK(c->func == fn, G, "func", __LINE__, "func==fn");
      CK(c->upvalue_count == 0, G, "uv count", __LINE__, "upvalue_count==0");
      CK(c->upvalues == nullptr, G, "uv null", __LINE__, "upvalues==nullptr");
      delete c; delete fn; }

    { FunctionObject* fn = FunctionObject::create("capture", 0);
      Value uv[2];
      uv[0] = Value::fromInt(10);
      uv[1] = Value::fromInt(20);
      ClosureObject* c = ClosureObject::create(fn, uv, 2);
      CK(c->upvalue_count == 2, G, "uv count 2", __LINE__, "upvalue_count==2");
      CK(c->upvalues != nullptr, G, "uv not null", __LINE__, "upvalues!=nullptr");
      CK(c->upvalues[0].getInt() == 10, G, "uv[0]==10", __LINE__, "getInt()==10");
      CK(c->upvalues[1].getInt() == 20, G, "uv[1]==20", __LINE__, "getInt()==20");
      delete[] c->upvalues;
      delete c; delete fn; }
}

// ============================================================================
// 6. Lexer 测试
// ============================================================================
static void test_lexer() {
    const char* G = "Lexer";

    { auto t = Lexer::analyze("");
      CK(t.size() >= 1 && t.back().kind == TokenKind::END, G, "empty src", __LINE__, "END"); }

    { auto t = Lexer::analyze("   \t\n  ");
      CK(t.size() >= 1 && t.back().kind == TokenKind::END, G, "whitespace", __LINE__, "END"); }

    { auto t = Lexer::analyze("42");
      CK(t.size() >= 2 && t[0].kind == TokenKind::INT && t[0].number == 42.0, G, "int 42", __LINE__, "INT 42"); }

    { auto t = Lexer::analyze("-5");
      CK(t.size() >= 2 && t[0].kind == TokenKind::MINUS && t[1].kind == TokenKind::INT && t[1].number == 5.0, G, "-5", __LINE__, "MINUS INT(5)"); }

    { auto t = Lexer::analyze("3.14");
      CK(t.size() >= 2 && t[0].kind == TokenKind::FLOAT && std::abs(t[0].number - 3.14) < 0.01, G, "float 3.14", __LINE__, "FLOAT 3.14"); }

    { auto t = Lexer::analyze("0xFF");
      CK(t.size() >= 2 && t[0].kind == TokenKind::INT && t[0].number == 255.0, G, "hex 0xFF", __LINE__, "INT 255"); }

    { auto t = Lexer::analyze("foo");
      CK(t.size() >= 2 && t[0].kind == TokenKind::IDENTIFIER && t[0].text == "foo", G, "identifier foo", __LINE__, "IDENTIFIER foo"); }

    { auto t = Lexer::analyze("_var");
      CK(t[0].kind == TokenKind::IDENTIFIER && t[0].text == "_var", G, "underscore id", __LINE__, "_var"); }

    CK(Lexer::analyze("var")[0].kind == TokenKind::VAR, G, "kw var", __LINE__, "VAR");
    CK(Lexer::analyze("if")[0].kind == TokenKind::IF, G, "kw if", __LINE__, "IF");
    CK(Lexer::analyze("func")[0].kind == TokenKind::FUNC, G, "kw func", __LINE__, "FUNC");
    CK(Lexer::analyze("return")[0].kind == TokenKind::RETURN, G, "kw return", __LINE__, "RETURN");
    CK(Lexer::analyze("true")[0].kind == TokenKind::TRUE, G, "kw true", __LINE__, "TRUE");
    CK(Lexer::analyze("false")[0].kind == TokenKind::FALSE, G, "kw false", __LINE__, "FALSE");
    CK(Lexer::analyze("nil")[0].kind == TokenKind::NIL, G, "kw nil", __LINE__, "NIL");
    CK(Lexer::analyze("and")[0].kind == TokenKind::AND, G, "kw and", __LINE__, "AND");
    CK(Lexer::analyze("or")[0].kind == TokenKind::OR, G, "kw or", __LINE__, "OR");
    CK(Lexer::analyze("not")[0].kind == TokenKind::NOT, G, "kw not", __LINE__, "NOT");

    { auto t = Lexer::analyze("\"hello\"");
      CK(t[0].kind == TokenKind::STRING && t[0].text == "hello", G, "string \"hello\"", __LINE__, "STRING hello"); }

    { auto t = Lexer::analyze("'world'");
      CK(t[0].kind == TokenKind::STRING && t[0].text == "world", G, "string 'world'", __LINE__, "STRING world"); }

    { auto t = Lexer::analyze("\"a\\nb\"");
      CK(t[0].text == "a\nb", G, "escape \\n", __LINE__, "a\\nb"); }

    { auto t = Lexer::analyze("\"a\\tb\"");
      CK(t[0].text == "a\tb", G, "escape \\t", __LINE__, "a\\tb"); }

    { auto t = Lexer::analyze("\"a\\\\b\"");
      CK(t[0].text == "a\\b", G, "escape \\\\", __LINE__, "a\\\\b"); }

    { auto t = Lexer::analyze("\"a\\\"b\"");
      CK(t[0].text == "a\"b", G, "escape \\\"", __LINE__, "a\\\"b"); }

    CK(Lexer::analyze("+")[0].kind == TokenKind::PLUS, G, "op +", __LINE__, "PLUS");
    CK(Lexer::analyze("-")[0].kind == TokenKind::MINUS, G, "op -", __LINE__, "MINUS");
    CK(Lexer::analyze("*")[0].kind == TokenKind::STAR, G, "op *", __LINE__, "STAR");
    CK(Lexer::analyze("/")[0].kind == TokenKind::SLASH, G, "op /", __LINE__, "SLASH");
    CK(Lexer::analyze("%")[0].kind == TokenKind::PERCENT, G, "op %", __LINE__, "PERCENT");

    { auto eq = Lexer::analyze("=="); auto ne = Lexer::analyze("!=");
      auto lt = Lexer::analyze("<");  auto le = Lexer::analyze("<=");
      auto gt = Lexer::analyze(">");  auto ge = Lexer::analyze(">=");
      CK(eq[0].kind == TokenKind::EQ, G, "cmp ==", __LINE__, "EQ");
      CK(ne[0].kind == TokenKind::NE, G, "cmp !=", __LINE__, "NE");
      CK(lt[0].kind == TokenKind::LT, G, "cmp <", __LINE__, "LT");
      CK(le[0].kind == TokenKind::LE, G, "cmp <=", __LINE__, "LE");
      CK(gt[0].kind == TokenKind::GT, G, "cmp >", __LINE__, "GT");
      CK(ge[0].kind == TokenKind::GE, G, "cmp >=", __LINE__, "GE"); }

    CK(Lexer::analyze("=")[0].kind == TokenKind::ASSIGN, G, "assign =", __LINE__, "ASSIGN");
    CK(Lexer::analyze("==")[0].kind == TokenKind::EQ, G, "eq ==", __LINE__, "EQ");
    CK(Lexer::analyze("+=")[0].kind == TokenKind::PLUS_ASSIGN, G, "+=", __LINE__, "PLUS_ASSIGN");
    CK(Lexer::analyze("-=")[0].kind == TokenKind::MINUS_ASSIGN, G, "-=", __LINE__, "MINUS_ASSIGN");
    CK(Lexer::analyze("*=")[0].kind == TokenKind::STAR_ASSIGN, G, "*=", __LINE__, "STAR_ASSIGN");

    CK(Lexer::analyze("(")[0].kind == TokenKind::LPAREN, G, "( ", __LINE__, "LPAREN");
    CK(Lexer::analyze(")")[0].kind == TokenKind::RPAREN, G, ") ", __LINE__, "RPAREN");
    CK(Lexer::analyze("{")[0].kind == TokenKind::LBRACE, G, "{ ", __LINE__, "LBRACE");
    CK(Lexer::analyze("}")[0].kind == TokenKind::RBRACE, G, "} ", __LINE__, "RBRACE");
    CK(Lexer::analyze("[")[0].kind == TokenKind::LBRACKET, G, "[ ", __LINE__, "LBRACKET");
    CK(Lexer::analyze("]")[0].kind == TokenKind::RBRACKET, G, "] ", __LINE__, "RBRACKET");
    CK(Lexer::analyze(";")[0].kind == TokenKind::SEMICOLON, G, "; ", __LINE__, "SEMICOLON");
    CK(Lexer::analyze(",")[0].kind == TokenKind::COMMA, G, ", ", __LINE__, "COMMA");
    CK(Lexer::analyze(".")[0].kind == TokenKind::DOT, G, ". ", __LINE__, "DOT");
    CK(Lexer::analyze(":")[0].kind == TokenKind::COLON, G, ": ", __LINE__, "COLON");

    CK(Lexer::analyze("->")[0].kind == TokenKind::ARROW, G, "->", __LINE__, "ARROW");
    CK(Lexer::analyze("<-")[0].kind == TokenKind::CHAN_RECEIVE, G, "<-", __LINE__, "CHAN_RECEIVE");
    CK(Lexer::analyze(":=")[0].kind == TokenKind::COLON_ASSIGN, G, ":=", __LINE__, "COLON_ASSIGN");
    CK(Lexer::analyze("++")[0].kind == TokenKind::PLUS_PLUS, G, "++", __LINE__, "PLUS_PLUS");
    CK(Lexer::analyze("--")[0].kind == TokenKind::MINUS_MINUS, G, "--", __LINE__, "MINUS_MINUS");
    CK(Lexer::analyze("?")[0].kind == TokenKind::QUESTION, G, "?", __LINE__, "QUESTION");

    { auto t = Lexer::analyze("42 // comment\n7");
      CK(t.size() >= 3 && t[0].kind == TokenKind::INT && t[1].kind == TokenKind::INT, G, "line comment", __LINE__, "42, 7"); }

    { auto t = Lexer::analyze("1 /* comment */ 2");
      CK(t[0].kind == TokenKind::INT && t[1].kind == TokenKind::INT, G, "block comment", __LINE__, "1, 2"); }

    { auto t = Lexer::analyze("var x = 1 + 2");
      CK(t.size() >= 7 && t[0].kind == TokenKind::VAR && t[1].kind == TokenKind::IDENTIFIER
        && t[2].kind == TokenKind::ASSIGN && t[3].kind == TokenKind::INT
        && t[4].kind == TokenKind::PLUS && t[5].kind == TokenKind::INT, G, "var x=1+2", __LINE__, "multi-token"); }

    { auto t = Lexer::analyze("1\n\n3");
      CK(t[0].line == 1 && t[1].line == 3, G, "line tracking", __LINE__, "lines 1,3"); }

    CK(Lexer::analyze("defer")[0].kind == TokenKind::DEFER, G, "kw defer", __LINE__, "DEFER");
    CK(Lexer::analyze("go")[0].kind == TokenKind::GO, G, "kw go", __LINE__, "GO");
    CK(Lexer::analyze("chan")[0].kind == TokenKind::CHAN, G, "kw chan", __LINE__, "CHAN");
    CK(Lexer::analyze("select")[0].kind == TokenKind::SELECT, G, "kw select", __LINE__, "SELECT");
    CK(Lexer::analyze("range")[0].kind == TokenKind::RANGE, G, "kw range", __LINE__, "RANGE");
    CK(Lexer::analyze("switch")[0].kind == TokenKind::SWITCH, G, "kw switch", __LINE__, "SWITCH");
    CK(Lexer::analyze("case")[0].kind == TokenKind::CASE, G, "kw case", __LINE__, "CASE");
    CK(Lexer::analyze("default")[0].kind == TokenKind::DEFAULT, G, "kw default", __LINE__, "DEFAULT");
    CK(Lexer::analyze("for")[0].kind == TokenKind::FOR, G, "kw for", __LINE__, "FOR");
    CK(Lexer::analyze("while")[0].kind == TokenKind::WHILE, G, "kw while", __LINE__, "WHILE");
    CK(Lexer::analyze("break")[0].kind == TokenKind::BREAK, G, "kw break", __LINE__, "BREAK");
    CK(Lexer::analyze("continue")[0].kind == TokenKind::CONTINUE, G, "kw continue", __LINE__, "CONTINUE");
    CK(Lexer::analyze("class")[0].kind == TokenKind::CLASS, G, "kw class", __LINE__, "CLASS");
    CK(Lexer::analyze("struct")[0].kind == TokenKind::STRUCT, G, "kw struct", __LINE__, "STRUCT");
    CK(Lexer::analyze("print")[0].kind == TokenKind::PRINT, G, "kw print", __LINE__, "PRINT");
    CK(Lexer::analyze("input")[0].kind == TokenKind::INPUT, G, "kw input", __LINE__, "INPUT");
    CK(Lexer::analyze("try")[0].kind == TokenKind::TRY, G, "kw try", __LINE__, "TRY");
    CK(Lexer::analyze("catch")[0].kind == TokenKind::CATCH, G, "kw catch", __LINE__, "CATCH");

    { auto t = Lexer::analyze("1e10");
      CK(t[0].kind == TokenKind::FLOAT && t[0].number == 1e10, G, "sci 1e10", __LINE__, "FLOAT 1e10"); }

    { auto t = Lexer::analyze("2.5E3");
      CK(t[0].kind == TokenKind::FLOAT && t[0].number == 2500.0, G, "sci 2.5E3", __LINE__, "FLOAT 2500"); }

    { auto t = Lexer::analyze("1+2*3");
      CK(t[0].kind == TokenKind::INT && t[1].kind == TokenKind::PLUS
        && t[2].kind == TokenKind::INT && t[3].kind == TokenKind::STAR
        && t[4].kind == TokenKind::INT, G, "1+2*3 seq", __LINE__, "INT+INT*INT"); }

    { auto t = Lexer::analyze("0");
      CK(t[0].kind == TokenKind::INT && t[0].number == 0.0, G, "zero literal", __LINE__, "INT 0"); }
}

// ============================================================================
// 7. InlineCache 测试
// ============================================================================
static void test_inline_cache() {
    const char* G = "InlineCache";

    { InlineCache ic;
      CK(ic.state == CacheState::UNINITIALIZED, G, "init state", __LINE__, "UNINIT"); }

    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(1));
      InlineCache ic;
      ic.lookup(m, "x");
      CK(ic.state == CacheState::MONOMORPHIC, G, "lookup->MONO", __LINE__, "MONOMORPHIC");
      CK(ic.cached_key == "x", G, "cached_key", __LINE__, "key==x");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(1));
      InlineCache ic;
      ic.lookup(m, "x");
      ic.lookup(m, "x");
      CK(ic.state == CacheState::MONOMORPHIC, G, "same key MONO", __LINE__, "MONOMORPHIC");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("a", Value::fromInt(1));
      m->set("b", Value::fromInt(2));
      InlineCache ic;
      ic.lookup(m, "a");
      ic.lookup(m, "b");
      CK(ic.state == CacheState::POLYMORPHIC, G, "diff key POLY", __LINE__, "POLYMORPHIC");
      delete[] reinterpret_cast<char*>(m); }

    { MapObject* m = MapObject::create();
      m->set("x", Value::fromInt(1));
      InlineCache ic;
      ic.lookup(m, "x");
      CK(ic.isHit("x"), G, "isHit same", __LINE__, "isHit");
      CK(!ic.isHit("y"), G, "isHit diff", __LINE__, "!isHit");
      ic.reset();
      CK(ic.state == CacheState::UNINITIALIZED, G, "reset", __LINE__, "UNINIT");
      delete[] reinterpret_cast<char*>(m); }

    { InlineCache ic;
      ic.update("key", Value::fromInt(42));
      CK(ic.state == CacheState::MONOMORPHIC, G, "update MONO", __LINE__, "MONO");
      CK(ic.cached_key == "key", G, "update key", __LINE__, "key");
      CK(ic.cached_value.getInt() == 42, G, "update val", __LINE__, "42");
      ic.update("a", Value::fromInt(1));
      ic.update("b", Value::fromInt(2));
      CK(ic.state == CacheState::POLYMORPHIC, G, "update POLY", __LINE__, "POLY");
      InlineCache ic2;
      ic2.update("x", Value::fromInt(1));
      ic2.update("x", Value::fromInt(99));
      CK(ic2.state == CacheState::MONOMORPHIC && ic2.cached_value.getInt() == 99, G, "update same", __LINE__, "99"); }

    G = "CallCache";

    { CallCache cc;
      CK(cc.state == CacheState::UNINITIALIZED, G, "cc init", __LINE__, "UNINIT");
      CK(cc.cached_func == nullptr, G, "cc null func", __LINE__, "nullptr"); }

    { FunctionObject* f1 = FunctionObject::create("f1", 0);
      CallCache cc;
      cc.set(f1, 0);
      CK(cc.state == CacheState::MONOMORPHIC, G, "cc set MONO", __LINE__, "MONO");
      CK(cc.isHit(f1), G, "cc hit", __LINE__, "hit");
      cc.set(f1, 0);
      CK(cc.state == CacheState::MONOMORPHIC, G, "cc same MONO", __LINE__, "MONO");
      FunctionObject* f2 = FunctionObject::create("f2", 0);
      cc.set(f2, 0);
      CK(cc.state == CacheState::POLYMORPHIC, G, "cc diff POLY", __LINE__, "POLY");
      cc.reset();
      CK(cc.state == CacheState::UNINITIALIZED, G, "cc reset", __LINE__, "UNINIT");
      delete f1; delete f2; }

    G = "PropertyCache";

    { PropertyCache pc;
      int mono, poly, mega;
      pc.stats(mono, poly, mega);
      CK(mono == 0 && poly == 0 && mega == 0, G, "pc init stats", __LINE__, "0,0,0"); }

    { MapObject* m = MapObject::create();
      m->set("field", Value::fromInt(42));
      PropertyCache pc;
      Value* v = pc.getProperty(reinterpret_cast<Object*>(m), "field");
      CK(v != nullptr, G, "getProperty found", __LINE__, "v!=nullptr");
      CK(v->getInt() == 42, G, "getProperty val", __LINE__, "42");
      bool ok = pc.setProperty(reinterpret_cast<Object*>(m), "field", Value::fromInt(99));
      CK(ok, G, "setProperty ok", __LINE__, "ok");
      CK(m->get("field").getInt() == 99, G, "setProperty val", __LINE__, "99");
      delete[] reinterpret_cast<char*>(m); }

    { StringObject* s = StringObject::create("hello");
      PropertyCache pc;
      Value* v = pc.getProperty(reinterpret_cast<Object*>(s), "field");
      CK(v == nullptr, G, "getProperty non-MAP", __LINE__, "nullptr");
      delete[] reinterpret_cast<char*>(s); }
}

// ============================================================================
// 8. IR 测试
// ============================================================================
static void test_ir() {
    const char* G = "IRModule";

    { IRModule m;
      CK(m.size() == 0, G, "empty", __LINE__, "size==0");
      CK(m.valid, G, "valid", __LINE__, "valid"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::NOP;
      m.instructions.push_back(ins);
      CK(m.size() == 1, G, "add ins", __LINE__, "size==1"); }

    { IRModule m;
      auto pos = m.resolveLabels();
      CK(pos.empty(), G, "resolve empty", __LINE__, "empty"); }

    { IRModule m;
      m.labels.push_back("L0");
      IRInstruction nop; nop.op = IROpcode::NOP; nop.aux = 0;
      m.instructions.push_back(nop);
      auto pos = m.resolveLabels();
      CK(pos.size() == 1 && pos[0] == 0, G, "resolve L0", __LINE__, "pos[0]==0"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::LOAD_CONST; ins.dest = 5;
      m.instructions.push_back(ins);
      CK(m.nextRegHint() == 6, G, "nextRegHint", __LINE__, "6"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::ADD; ins.type = IRType::INT;
      ins.dest = 0; ins.a = 1; ins.b = 2;
      m.instructions.push_back(ins);
      std::string d = m.dump();
      CK(!d.empty(), G, "dump", __LINE__, "!empty"); }

    CK(strcmp(IRModule::opName(IROpcode::NOP), "NOP") == 0, G, "opName NOP", __LINE__, "NOP");
    CK(strcmp(IRModule::opName(IROpcode::ADD), "ADD") == 0, G, "opName ADD", __LINE__, "ADD");
    CK(strcmp(IRModule::opName(IROpcode::HALT), "HALT") == 0, G, "opName HALT", __LINE__, "HALT");
    CK(strcmp(IRModule::typeName(IRType::INT), "int") == 0, G, "typeName int", __LINE__, "int");
    CK(strcmp(IRModule::typeName(IRType::FLOAT), "float") == 0, G, "typeName float", __LINE__, "float");
    CK(strcmp(IRModule::typeName(IRType::BOOL), "bool") == 0, G, "typeName bool", __LINE__, "bool");

    { IRModule m;
      IRConstant c; c.type = IRType::INT; c.number = 42;
      m.constants.push_back(c);
      CK(m.constants.size() == 1 && m.constants[0].number == 42.0, G, "const pool", __LINE__, "42"); }

    { IRModule m;
      m.globalNames.push_back("x");
      m.globalNames.push_back("y");
      CK(m.globalNames.size() == 2 && m.globalNames[0] == "x", G, "globalNames", __LINE__, "x"); }

    G = "IRVerifier";

    { IRModule m; IRVerifier v;
      CK(v.verify(m), G, "verify empty", __LINE__, "true"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::HALT;
      m.instructions.push_back(ins);
      IRVerifier v;
      CK(v.verify(m), G, "verify HALT", __LINE__, "true"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::ADD; ins.type = IRType::BOOL; ins.dest = 0;
      m.instructions.push_back(ins);
      IRVerifier v;
      CK(!v.verify(m), G, "reject ADD BOOL", __LINE__, "false"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::EQ; ins.type = IRType::INT;
      m.instructions.push_back(ins);
      IRVerifier v;
      CK(!v.verify(m), G, "reject EQ INT", __LINE__, "false"); }

    { IRModule m;
      IRInstruction i1; i1.op = IROpcode::LOAD_CONST; i1.dest = 0;
      m.instructions.push_back(i1);
      IRInstruction i2; i2.op = IROpcode::STORE_GLOBAL; i2.a = 10;
      m.instructions.push_back(i2);
      IRVerifier v;
      CK(!v.verify(m), G, "reject reg overflow", __LINE__, "false"); }

    { IRModule m;
      IRInstruction ins; ins.op = IROpcode::JUMP; ins.aux = 99;
      m.instructions.push_back(ins);
      IRVerifier v;
      CK(!v.verify(m), G, "reject jump miss", __LINE__, "false"); }

    { IRModule m;
      m.labels.push_back("L0");
      IRInstruction li; li.op = IROpcode::NOP; li.aux = 0;
      m.instructions.push_back(li);
      IRInstruction ji; ji.op = IROpcode::JUMP; ji.aux = 0;
      m.instructions.push_back(ji);
      IRVerifier v;
      CK(v.verify(m), G, "verify jump OK", __LINE__, "true"); }
}

// ============================================================================
// 9. Dictionary 测试
// ============================================================================
static void test_dictionary() {
    const char* G = "Dictionary";

    { Dict d;
      CK(d.size() == 0, G, "empty", __LINE__, "size==0");
      CK(!d.has("x"), G, "has missing", __LINE__, "!has()"); }

    { Dict d;
      d.set("x", 42);
      auto* e = d.get("x");
      CK(e != nullptr, G, "get int", __LINE__, "e!=nullptr");
      CK(e->type == KeyType::INT, G, "type INT", __LINE__, "INT");
      CK(e->getInt() == 42, G, "val 42", __LINE__, "42"); }

    { Dict d;
      d.set("name", "hello");
      auto* e = d.get("name");
      CK(e != nullptr, G, "get str", __LINE__, "e!=nullptr");
      CK(e->type == KeyType::STR, G, "type STR", __LINE__, "STR");
      CK(strcmp(e->getStr(), "hello") == 0, G, "val hello", __LINE__, "hello"); }

    { Dict d;
      int dummy = 0;
      d.set("ptr", &dummy);
      auto* e = d.get("ptr");
      CK(e != nullptr, G, "get ptr", __LINE__, "e!=nullptr");
      CK(e->type == KeyType::PTR, G, "type PTR", __LINE__, "PTR");
      CK(e->getPtr() == &dummy, G, "val ptr", __LINE__, "ptr"); }

    { Dict d;
      d.set("x", 1);
      CK(d.has("x"), G, "has x", __LINE__, "has");
      CK(!d.has("y"), G, "no y", __LINE__, "!has");
      d.erase("x");
      CK(!d.has("x"), G, "erased", __LINE__, "!has"); }

    { Dict d;
      d.set("a", 1); d.set("b", 2);
      d.clear();
      CK(d.size() == 0, G, "clear", __LINE__, "size==0"); }

    { Dict d;
      d.set("a", 1);
      d.set("b", 2);
      CK(d.size() == 2, G, "size 2", __LINE__, "2");
      d.erase("a");
      CK(d.size() == 1, G, "size 1", __LINE__, "1"); }

    { Dict d;
      d.set("x", 1); d.set("x", 2);
      CK(d.get("x")->getInt() == 2, G, "overwrite", __LINE__, "2");
      CK(d.size() == 1, G, "size 1 after overwrite", __LINE__, "1"); }

    { Dict d;
      CK(d.get("missing") == nullptr, G, "get missing", __LINE__, "nullptr"); }
}

// ============================================================================
// 10. Opcode 测试
// ============================================================================
static void test_opcode() {
    const char* G = "Opcode";

    { Instruction i;
      CK(i.op == OP_NOP, G, "default NOP", __LINE__, "NOP");
      CK(i.a == 0 && i.b == 0 && i.c == 0, G, "default operands 0", __LINE__, "0,0,0"); }

    { Instruction i(OP_PRINT, 3);
      CK(i.op == OP_PRINT && i.a == 3, G, "1 operand", __LINE__, "PRINT 3"); }

    { Instruction i(OP_LOAD_GLOBAL, 1, 2);
      CK(i.op == OP_LOAD_GLOBAL && i.a == 1 && i.b == 2, G, "2 operands", __LINE__, "1,2"); }

    { Instruction i(OP_ADD_INT, 0, 1, 2);
      CK(i.op == OP_ADD_INT && i.a == 0 && i.b == 1 && i.c == 2, G, "3 operands", __LINE__, "0,1,2"); }

    CK(OP_ADD_INT != OP_SUB_INT, G, "UNIQUE ADD/SUB INT", __LINE__, "!=");
    CK(OP_ADD_FLOAT != OP_SUB_FLOAT, G, "UNIQUE ADD/SUB FLOAT", __LINE__, "!=");
    CK(OP_EQ != OP_NE, G, "UNIQUE EQ/NE", __LINE__, "!=");
    CK(OP_AND != OP_OR, G, "UNIQUE AND/OR", __LINE__, "!=");
    CK(OP_JUMP != OP_JUMP_IF_FALSE, G, "UNIQUE JUMP", __LINE__, "!=");
}

// ============================================================================
// 11. ChannelObject 测试
// ============================================================================
static void test_channel() {
    const char* G = "ChannelObject";

    { ChannelObject* ch = ChannelObject::create();
      CK(ch != nullptr, G, "create", __LINE__, "ch!=nullptr");
      CK(ch->type == ObjectType::CHANNEL, G, "type", __LINE__, "CHANNEL");
      CK(ch->capacity == 0, G, "capacity 0", __LINE__, "0");
      CK(!ch->closed, G, "not closed", __LINE__, "!closed");
      CK(ch->isEmpty(), G, "empty", __LINE__, "isEmpty");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create(5);
      CK(ch->capacity == 5, G, "buffered cap", __LINE__, "5");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create();
      CK(ch->send(Value::fromInt(42)), G, "send", __LINE__, "true");
      Value v;
      CK(ch->recv(v), G, "recv", __LINE__, "true");
      CK(v.getInt() == 42, G, "recv val", __LINE__, "42");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create();
      Value v;
      CK(!ch->recv(v), G, "recv empty", __LINE__, "false");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create();
      ch->close();
      CK(ch->isClosed(), G, "closed", __LINE__, "isClosed");
      CK(!ch->send(Value::fromInt(1)), G, "send closed", __LINE__, "false");
      Value v;
      CK(!ch->recv(v), G, "recv closed empty", __LINE__, "false");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create(2);
      CK(ch->send(Value::fromInt(1)), G, "buf send 1", __LINE__, "true");
      CK(ch->send(Value::fromInt(2)), G, "buf send 2", __LINE__, "true");
      CK(!ch->send(Value::fromInt(3)), G, "buf send full", __LINE__, "false");
      delete ch; }

    { ChannelObject* ch = ChannelObject::create();
      CK(ch->trySend(Value::fromInt(10)), G, "trySend", __LINE__, "true");
      Value v;
      CK(ch->recv(v), G, "trySend recv", __LINE__, "true");
      CK(v.getInt() == 10, G, "trySend val", __LINE__, "10");
      delete ch; }
}

// ============================================================================
// main
// ============================================================================
int main() {
    printf("========================================\n");
    printf("  EKO C++ Unit Tests\n");
    printf("========================================\n");

    printf("\n--- Value ---\n");
    test_value();
    printf("\n--- MapObject ---\n");
    test_map();
    printf("\n--- ArrayObject ---\n");
    test_array();
    printf("\n--- StringObject ---\n");
    test_string();
    printf("\n--- FunctionObject / ClosureObject ---\n");
    test_function_closure();
    printf("\n--- Lexer ---\n");
    test_lexer();
    printf("\n--- InlineCache ---\n");
    test_inline_cache();
    printf("\n--- IRModule / IRVerifier ---\n");
    test_ir();
    printf("\n--- Dictionary ---\n");
    test_dictionary();
    printf("\n--- Opcode ---\n");
    test_opcode();
    printf("\n--- ChannelObject ---\n");
    test_channel();

    printf("\n========================================\n");
    printf("  Result: %d total / %d passed / %d failed\n", g_total, g_passed, g_failed);
    printf("========================================\n");

    if (g_failed > 0) {
        printf("\nFailures:\n");
        for (auto& f : g_failures) printf("  %s\n", f.c_str());
    }

    return g_failed == 0 ? 0 : 1;
}
