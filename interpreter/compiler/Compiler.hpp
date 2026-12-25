#ifndef COMPILER_HPP
#define COMPILER_HPP

#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <map>
#include <functional>
#include <cstdint>
#include <iostream>

#include "Lexer.hpp"
#include "../core/Opcode.hpp"
#include "../core/Value.hpp"
#include "../core/Object.hpp"

// 编译器：复用统一词法器（interpreter/compiler/Lexer.hpp）产出的 token 流，
// 不再内联任何扫描逻辑（见 docs/tech/01-lexer-config.md 1.5）。
// 注意：操作数顺序严格匹配 VM（含 VMOptimized）的读取约定。
class Compiler {
private:
    std::vector<uint8_t> bytecode;
    std::vector<Value> constants;
    uint8_t nextReg;

    // ---- 函数表（5.2）----
    struct FunctionInfo {
        std::string name;
        uint16_t entry;     // 函数首条指令在 bytecode 中的偏移
        uint8_t arity;      // 形参个数
        uint8_t nlocals;    // 局部变量槽数量（含形参）
        uint8_t upvalueCount; // upvalue 数量
    };
    std::vector<FunctionInfo> functions;
    std::unordered_map<std::string, uint8_t> functionIndex; // name -> functions 下标
    std::unordered_map<std::string, std::unordered_map<std::string, uint8_t>> classMethods; // 类名 -> 方法名 -> 函数索引
    std::unordered_map<std::string, std::string> classBases; // 类名 -> 单继承基类
    std::unordered_map<std::string, std::unordered_map<std::string, uint8_t>> classVTables; // 类名 -> 虚表（方法名 -> 函数槽位）
    std::unordered_map<std::string, std::unordered_map<std::string, uint8_t>> classMethodArity; // 类名 -> 方法名 -> 形参数（不含 self）
    std::unordered_map<std::string, std::unordered_set<std::string>> classOverrides; // 类名 -> 显式 override 方法
    std::unordered_map<std::string, int> classIds; // 类名 -> 运行时类 ID（vptr）
    struct FieldInit { std::string name; size_t start; size_t end; };
    std::unordered_map<std::string, std::vector<FieldInit>> classFieldInits; // 类名 -> 字段默认初始化表达式 token 区间

    // 当前正在编译的函数的局部变量/形参作用域（5.3）
    struct Scope {
        std::unordered_map<std::string, uint8_t> locals; // 名字 -> 局部槽
        uint8_t localCount;   // 已分配的局部槽数量
        uint8_t maxLocals;    // 该函数需要的局部槽上限
        bool inFunction;      // 是否处于函数体内
        int functionIndex;    // 该 scope 所属函数在 functions 中的索引 (-1=模块级)
    };
    Scope scope;
    std::vector<Scope> scopeChain; // 作用域链：用于闭包 upvalue 查找
    struct UpvalueInfo {
        uint8_t scopeDepth;   // 来自第几层外层作用域 (0=当前)
        uint8_t slot;         // 在那个作用域中的局部槽位
        bool isLocal;         // true=来自局部变量, false=来自另一层 upvalue
    };
    std::vector<std::vector<UpvalueInfo>> functionUpvalues; // 每个函数的 upvalue 描述

    Lexer lexer;
    std::vector<Token> tokens;
    size_t pos;

    // ---- 错误报告 ----
    struct CompileError {
        size_t line;
        size_t column;
        std::string message;
    };
    std::vector<CompileError> errors_;
    bool hasError_ = false;

    // ---- 循环 break/continue 支持 ----
    struct LoopInfo {
        size_t loopStart;      // 循环体开始位置（用于 continue）
        size_t exitJumpPatch;  // 需要 patch 的 JUMP_IF_FALSE 偏移（用于 break）
        std::vector<size_t> breakPatches; // break 跳转的 patch 位置列表
    };
    std::vector<LoopInfo> loopStack_;

    inline void reportError(const std::string& msg) {
        size_t line = 1, col = 1;
        if (pos > 0 && pos <= tokens.size()) {
            const Token& t = tokens[pos - 1];
            if (t.line > 0) line = t.line;
            if (t.column > 0) col = t.column;
        }
        errors_.push_back({line, col, msg});
        hasError_ = true;
    }

    inline bool hasErrors() const { return hasError_; }

    inline uint8_t allocReg() {
        if (nextReg >= 255) {
            reportError("register overflow: too many live values (max 255)");
            return 255;
        }
        return nextReg++;
    }

    inline size_t addConstantChecked(const Value& v) {
        size_t idx = addConstant(v);
        if (idx >= 256) {
            reportError("constant pool overflow: too many constants (max 256)");
            return 255;
        }
        return idx;
    }

    inline Token nextToken() {
        if (pos < tokens.size()) return tokens[pos++];
        Token t;
        t.kind = TokenKind::END;
        return t;
    }

    inline Token peek() const {
        if (pos < tokens.size()) return tokens[pos];
        Token t;
        t.kind = TokenKind::END;
        return t;
    }

    inline size_t savePos() { return pos; }
    inline void restorePos(size_t p) { pos = p; }

    inline void emit(uint8_t b) { bytecode.push_back(b); }

    inline void emitJump(uint8_t opcode) {
        emit(opcode);
        emit(0);
        emit(0);
    }

    // jumpPos 指向 2 字节偏移量的首字节。注意：VM 的 readShort 按小端读取，
    // 因此此处也按小端写入（低字节在前）。
    inline void patchJump(size_t jumpPos) {
        size_t jump = bytecode.size();
        bytecode[jumpPos] = jump & 0xFF;
        bytecode[jumpPos + 1] = (jump >> 8) & 0xFF;
    }

    inline uint8_t addConstant(const Value& v) {
        for (size_t i = 0; i < constants.size(); i++) {
            if (constants[i] == v) return static_cast<uint8_t>(i);
        }
        if (constants.size() >= 256) {
            reportError("constant pool overflow: too many constants (max 256)");
            return 0;
        }
        constants.push_back(v);
        return static_cast<uint8_t>(constants.size() - 1);
    }

    // 字符串常量去重 / 驻留（5.4）
    inline uint8_t addStringConstant(const std::string& s) {
        for (size_t i = 0; i < constants.size(); i++) {
            if (constants[i].type == ValueType::OBJECT && constants[i].as_object) {
                auto* so = static_cast<StringObject*>(constants[i].as_object);
                if (so->type == ObjectType::STRING && so->str() == s)
                    return static_cast<uint8_t>(i);
            }
        }
        Value v;
        v.type = ValueType::OBJECT;
        v.as_object = StringObject::create(s.c_str());
        if (constants.size() >= 256) {
            reportError("constant pool overflow: too many string constants (max 256)");
            return 0;
        }
        constants.push_back(v);
        return static_cast<uint8_t>(constants.size() - 1);
    }

    // ---- 局部变量（5.3）----
    inline uint8_t declareLocal(const std::string& name) {
        uint8_t slot = scope.localCount++;
        if (scope.localCount > scope.maxLocals) scope.maxLocals = scope.localCount;
        scope.locals[name] = slot;
        return slot;
    }

    inline int lookupLocal(const std::string& name) const {
        auto it = scope.locals.find(name);
        if (it != scope.locals.end()) return it->second;
        return -1;
    }

    // 在作用域链中查找变量，返回 {scopeDepth, slot} 或 {-1,-1}
    struct LookupResult { int scopeDepth; uint8_t slot; bool found; };
    inline LookupResult lookupInChain(const std::string& name) const {
        // 搜索当前 scope
        {
            auto it = scope.locals.find(name);
            if (it != scope.locals.end()) return {0, it->second, true};
        }
        // 搜索 scopeChain (从最近的外层往远)
        for (int i = static_cast<int>(scopeChain.size()) - 1; i >= 0; --i) {
            auto it = scopeChain[i].locals.find(name);
            if (it != scopeChain[i].locals.end()) {
                return {static_cast<int>(scopeChain.size()) - i, it->second, true};
            }
        }
        return {-1, 0, false};
    }

    // 记录一个 upvalue 捕获，返回在当前函数 upvalue 列表中的索引
    inline uint8_t addUpvalue(uint8_t scopeDepth, uint8_t slot, bool isLocal) {
        int curFn = static_cast<int>(functions.size()) - 1;
        if (curFn < 0) return 0;
        auto& uvs = functionUpvalues[curFn];
        // 去重：同一变量只捕获一次
        for (uint8_t i = 0; i < uvs.size(); ++i) {
            if (uvs[i].scopeDepth == scopeDepth && uvs[i].slot == slot && uvs[i].isLocal == isLocal)
                return i;
        }
        uvs.push_back({scopeDepth, slot, isLocal});
        return static_cast<uint8_t>(uvs.size() - 1);
    }

    // ---- 函数定义（5.2）----
    // 跳过静态类型标注 ': Type'（VM 后端忽略类型，仅由 SemanticAnalyzer 校验）
    inline void skipTypeAnnotation() {
        if (peek().kind == TokenKind::COLON) {
            nextToken();
            if (peek().kind == TokenKind::AMPERSAND) {
                nextToken();
                if (peek().kind == TokenKind::LIFETIME) nextToken();
                if (peek().kind == TokenKind::IDENTIFIER && peek().text == "mut") nextToken();
            }
            if (peek().kind == TokenKind::IDENTIFIER) nextToken();
            if (peek().kind == TokenKind::LT) {
                nextToken();
                while (peek().kind != TokenKind::GT && peek().kind != TokenKind::END) nextToken();
                if (peek().kind == TokenKind::GT) nextToken();
            }
        }
    }

    inline Token expectBodyStart() {
        Token t = nextToken();
        if (t.kind == TokenKind::COLON) {
            restorePos(savePos() - 1);
            skipTypeAnnotation();
            t = nextToken();
        }
        return t;
    }

    inline void parseFunctionDef() {
        Token nameTok = nextToken(); // IDENTIFIER
        if (nameTok.kind != TokenKind::IDENTIFIER) return;

        if (peek().kind == TokenKind::LT) {
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::GT &&
                   tokens[pos].kind != TokenKind::LPAREN) pos++;
            if (pos < tokens.size() && tokens[pos].kind == TokenKind::GT) pos++;
        }
        if (nextToken().kind != TokenKind::LPAREN) return;

        // 收集形参名
        std::vector<std::string> params;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1); // 退回，重新读取该 token
            while (true) {
                Token p = nextToken();
                if (p.kind == TokenKind::CONST) p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER && (p.text == "own" || p.text == "mut") &&
                    peek().kind == TokenKind::IDENTIFIER) p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER) params.push_back(p.text);
                skipTypeAnnotation();
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        if (expectBodyStart().kind != TokenKind::LBRACE) return;

        // 在函数体前放一条跳过指令：模块级顺序执行不会落入函数体，
        // 而 OP_CALL 会跳到 entry（跳过指令之后）开始执行函数体。
        emit(OP_JUMP);
        emit(0);
        emit(0);
        size_t jumpPos = bytecode.size() - 2;
        uint16_t entry = static_cast<uint16_t>(bytecode.size()); // 函数体真实起点

        // 提前注册函数，使递归调用（函数体内引用自身）在编译函数体时可见
        uint8_t idx = static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = nameTok.text;
        info.entry = entry;
        info.arity = static_cast<uint8_t>(params.size());
        functions.push_back(info);
        functionIndex[nameTok.text] = idx;
        functionUpvalues.push_back({}); // 为新函数初始化 upvalue 列表

        // 进入新作用域，形参占前 arity 个槽
        Scope saved = scope;
        scopeChain.push_back(saved); // 将当前作用域推入链
        scope = Scope{};
        scope.inFunction = true;
        scope.functionIndex = static_cast<int>(idx);
        for (const auto& p : params) declareLocal(p);

        parseBlock(); // 解析函数体 { ... }，parseBlock 会消费匹配的 "}"

        // 函数体结尾隐含 return nil
        emit(OP_LOAD_CONST);
        emit(0);
        emit(addConstant(Value::fromNil()));
        emit(OP_RETURN);
        emit(0); // RETURN 的 src 寄存器

        // 回填 upvalue 信息到函数元数据
        info.nlocals = scope.maxLocals;
        info.upvalueCount = static_cast<uint8_t>(functionUpvalues[idx].size());
        scopeChain.pop_back(); // 恢复外层作用域
        scope = saved;

        patchJump(jumpPos); // 模块级执行跳过整个函数体

        functions[idx] = info; // 回填（nlocals 已在上方设置）

        // 如果在函数体内定义，创建闭包并存为局部变量
        if (scope.inFunction) {
            uint8_t cloReg = allocReg();
            // 先加载被捕获的外层变量到连续寄存器
            std::vector<uint8_t> uvRegs;
            auto& uvs = functionUpvalues[idx];
            for (uint8_t i = 0; i < uvs.size(); ++i) {
                uint8_t uvReg = allocReg();
                uvRegs.push_back(uvReg);
                emit(OP_LOAD_LOCAL);
                emit(uvReg);
                emit(uvs[i].slot);
            }
            emit(OP_CLOSURE);
            emit(cloReg);
            emit(idx);
            emit(static_cast<uint8_t>(uvs.size()));
            for (uint8_t reg : uvRegs) {
                emit(reg); // 源寄存器索引
            }
            declareLocal(nameTok.text);
            emit(OP_STORE_LOCAL); emit(cloReg); emit(scope.locals[nameTok.text]);
        }
    }

    inline int lookupFunction(const std::string& name) const {
        auto it = functionIndex.find(name);
        if (it != functionIndex.end()) return it->second;
        return -1;
    }

    // 7.7 类方法：class Name { func method(self, ...) { ... } }。
    // 方法以 "ClassName.method" 注册为函数，首参 self 当作普通形参。
    inline void parseMethod(const std::string& className, bool isOverride = false) {
        Token nameTok = nextToken(); // 方法名（IDENTIFIER）
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LPAREN) return;

        std::vector<std::string> params;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                Token p = nextToken();
                if (p.kind == TokenKind::CONST) p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER && (p.text == "own" || p.text == "mut") &&
                    peek().kind == TokenKind::IDENTIFIER) p = nextToken();
                if (p.kind == TokenKind::IDENTIFIER) params.push_back(p.text);
                skipTypeAnnotation();
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }
        if (params.empty() || params[0] != "self") params.insert(params.begin(), "self");
        if (expectBodyStart().kind != TokenKind::LBRACE) return;

        emit(OP_JUMP);
        emit(0);
        emit(0);
        size_t jumpPos = bytecode.size() - 2;
        uint16_t entry = static_cast<uint16_t>(bytecode.size());

        std::string fullName = className + "." + nameTok.text;
        uint8_t idx = static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = fullName;
        info.entry = entry;
        info.arity = static_cast<uint8_t>(params.size());
        functions.push_back(info);
        functionIndex[fullName] = idx;
        classMethods[className][nameTok.text] = idx;
        classMethodArity[className][nameTok.text] = static_cast<uint8_t>(params.size() - 1);
        if (isOverride) classOverrides[className].insert(nameTok.text);
        functionUpvalues.push_back({});

        Scope saved = scope;
        scopeChain.push_back(saved);
        scope = Scope{};
        scope.inFunction = true;
        for (const auto& p : params) declareLocal(p);
        scope.locals["this"] = 0;

        parseBlock(); // 方法体 { ... }，parseBlock 消费匹配的 '}'

        emit(OP_LOAD_CONST);
        emit(0);
        emit(addConstant(Value::fromNil()));
        emit(OP_RETURN);
        emit(0);

        info.nlocals = scope.maxLocals;
        info.upvalueCount = static_cast<uint8_t>(functionUpvalues[idx].size());
        scopeChain.pop_back();
        scope = saved;
        patchJump(jumpPos);
        functions[idx] = info;
    }

    // 7.7 类定义（class 已由调用方消费）
    inline void parseClassDef() {
        Token nameTok = nextToken(); // 类名（IDENTIFIER）
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        std::string base;
        if (peek().kind == TokenKind::COLON ||
            (peek().kind == TokenKind::IDENTIFIER && peek().text == "extends")) {
            nextToken(); // ':' 或 'extends'
            if (peek().kind == TokenKind::IDENTIFIER) base = nextToken().text;
        }
        classBases[nameTok.text] = base;
        classMethods[nameTok.text]; // 确保类条目存在（即便无方法）
        if (!classIds.count(nameTok.text))
            classIds[nameTok.text] = static_cast<int>(classIds.size());
        if (nextToken().kind != TokenKind::LBRACE) return; // 类体 '{'

        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) return;
            if (t.kind == TokenKind::FUNC) {
                parseMethod(nameTok.text);
            } else if (t.kind == TokenKind::IDENTIFIER && t.text == "override") {
                if (peek().kind == TokenKind::FUNC) nextToken();
                parseMethod(nameTok.text, true);
            } else if (t.kind == TokenKind::VAR || t.kind == TokenKind::CONST ||
                       (t.kind == TokenKind::IDENTIFIER &&
                        (t.text == "own" || t.text == "weak"))) {
                Token fTok = nextToken();
                if (fTok.kind == TokenKind::IDENTIFIER &&
                    (fTok.text == "own" || fTok.text == "weak")) fTok = nextToken();
                if (fTok.kind != TokenKind::IDENTIFIER) return;
                skipTypeAnnotation();
                if (peek().kind == TokenKind::ASSIGN) nextToken();
                size_t start = pos;
                int depth = 0;
                while (pos < tokens.size()) {
                    Token u = tokens[pos];
                    if (depth == 0 && (u.kind == TokenKind::SEMICOLON || u.kind == TokenKind::RBRACE ||
                                       u.kind == TokenKind::END || u.kind == TokenKind::FUNC ||
                                       u.kind == TokenKind::VAR || u.kind == TokenKind::CONST ||
                                       u.kind == TokenKind::CLASS ||
                                       (u.kind == TokenKind::IDENTIFIER && u.text == "override"))) break;
                    if (u.kind == TokenKind::LPAREN || u.kind == TokenKind::LBRACKET || u.kind == TokenKind::LBRACE) depth++;
                    else if (u.kind == TokenKind::RPAREN || u.kind == TokenKind::RBRACKET || u.kind == TokenKind::RBRACE) {
                        if (depth == 0) break;
                        depth--;
                    }
                    pos++;
                }
                size_t end = pos;
                if (pos < tokens.size() && tokens[pos].kind == TokenKind::SEMICOLON) pos++;
                classFieldInits[nameTok.text].push_back({fTok.text, start, end});
            } else {
                pos--; // 其它成员语句交给 parseStatement
                parseStatement();
            }
        }
    }

    // ---- 表达式解析 ----

    uint8_t parseFactor() {
        Token tok = nextToken();

        if (tok.kind == TokenKind::IDENTIFIER &&
            (tok.text == "size_of" || tok.text == "align_of") &&
            peek().kind == TokenKind::LT) {
            size_t base = savePos() - 1;
            std::string kw = tok.text;
            std::string ty;
            size_t end = base;
            if (eko_layout::parseLayoutTypeFromTokens(tokens, base, end, ty)) {
                int size = 0, align = 0;
                if (eko_layout::layoutOf(ty, size, align)) {
                    restorePos(end);
                    uint8_t reg = allocReg();
                    emit(OP_LOAD_CONST); emit(reg);
                    emit(addConstant(Value::fromInt(kw == "size_of" ? size : align)));
                    return parseIndexPostfix(reg);
                }
            }
            restorePos(base);
        }

        if (tok.kind == TokenKind::MINUS) {
            uint8_t v = parseFactor();
            uint8_t dst = allocReg();
            emit(OP_NEG_FLOAT);
            emit(dst);
            emit(v);
            return parseIndexPostfix(dst);
        }
        if (tok.kind == TokenKind::PLUS) {
            uint8_t v = parseFactor();
            return parseIndexPostfix(v);
        }

        if (tok.kind == TokenKind::INT) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromInt(static_cast<int64_t>(tok.number))));
            return parseIndexPostfix(reg);
        }
        if (tok.kind == TokenKind::FLOAT) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromFloat(tok.number)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::STRING) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addStringConstant(tok.text));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::TRUE) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromBool(true)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::FALSE) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromBool(false)));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::NIL) {
            uint8_t reg = allocReg();
            emit(OP_LOAD_CONST);
            emit(reg);
            emit(addConstant(Value::fromNil()));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::IDENTIFIER) {
            // 函数调用？
            size_t sp = savePos();
            Token peek = nextToken();
            if (peek.kind == TokenKind::LPAREN) {
                if (tok.text == "len" || tok.text == "has" || tok.text == "append" ||
                    tok.text == "make" || tok.text == "panic" || tok.text == "recover" ||
                    tok.text == "new" || tok.text == "delete" || tok.text == "cap" ||
                    tok.text == "int" || tok.text == "float64" || tok.text == "string" || tok.text == "bool" ||
                    tok.text == "move") {
                    return parseIndexPostfix(parseBuiltinCall(tok.text));
                }
                if (classMethods.count(tok.text)) {
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                        parseExpression();
                        if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    return parseIndexPostfix(emitClassNew(tok.text));
                }
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 检查是否是闭包（有 upvalue）
                    bool hasUV = (fn >= 0 && fn < static_cast<int>(functionUpvalues.size()) && !functionUpvalues[fn].empty());
                    if (hasUV) {
                        // 闭包调用：先加载函数变量，然后调用
                        restorePos(sp);
                        // 加载变量
                        int local = lookupLocal(tok.text);
                        uint8_t reg;
                        if (local >= 0) {
                            reg = allocReg();
                            emit(OP_LOAD_LOCAL); emit(reg); emit(static_cast<uint8_t>(local));
                        } else {
                            reg = allocReg();
                            emit(OP_LOAD_GLOBAL); emit(reg); emit(addStringConstant(tok.text));
                        }
                        nextToken(); // consume '('
                        return parseIndexPostfix(parseClosureCall(reg));
                    }
                    return parseIndexPostfix(parseCall(tok.text, static_cast<uint8_t>(fn)));
                }
                // 不是已知函数：可能是闭包变量调用
                // 先加载变量，然后检查是否跟 '('
                restorePos(sp);
            } else {
                restorePos(sp);
            }

            // 局部变量？
            int local = lookupLocal(tok.text);
            if (local >= 0) {
                uint8_t reg = allocReg();
                emit(OP_LOAD_LOCAL);
                emit(reg);
                emit(static_cast<uint8_t>(local));
                // 检查是否是函数调用：变量后面跟 '('
                size_t sp2 = savePos();
                Token peek2 = nextToken();
                if (peek2.kind == TokenKind::LPAREN) {
                    // 闭包调用
                    return parseIndexPostfix(parseClosureCall(reg));
                }
                restorePos(sp2);
                return parseIndexPostfix(reg);
            }

            // upvalue (外层作用域变量)?
            if (!scopeChain.empty()) {
                auto uv = lookupInChain(tok.text);
                if (uv.found) {
                    uint8_t uvIdx = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
                    uint8_t reg = allocReg();
                    emit(OP_LOAD_UPVALUE);
                    emit(reg);
                    emit(uvIdx);
                    // 检查是否是函数调用
                    size_t sp2 = savePos();
                    Token peek2 = nextToken();
                    if (peek2.kind == TokenKind::LPAREN) {
                        return parseIndexPostfix(parseClosureCall(reg));
                    }
                    restorePos(sp2);
                    return parseIndexPostfix(reg);
                }
            }

            // 否则当作全局
            uint8_t reg = allocReg();
            emit(OP_LOAD_GLOBAL);
            emit(reg);
            emit(addStringConstant(tok.text));
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::LPAREN) {
            uint8_t reg = parseExpression();
            if (nextToken().kind != TokenKind::RPAREN) {
                // 缺少右括号：容错，继续
            }
            return parseIndexPostfix(reg);
        }

        if (tok.kind == TokenKind::LBRACKET) {
            // 列表字面量 [e1, e2, ...]（'[' 已由 tok 消费）
            return parseListLiteral();
        }
        if (tok.kind == TokenKind::LBRACE) {
            // 字典字面量 {"k": v, ...}（'{' 已由 tok 消费）
            return parseMapLiteral();
        }

        return 0;
    }

    // 类实例化：A(args) -> 创建携带 vptr 与虚表槽位的实例
    uint8_t emitClassNew(const std::string& className) {
        uint8_t inst = allocReg();
        emit(OP_STRUCT_NEW); emit(inst); emit(0);
        uint8_t vptrKey = addStringConstant("__vptr");
        uint8_t vptrReg = allocReg();
        emit(OP_LOAD_CONST); emit(vptrReg); emit(addConstant(Value::fromInt(classIds[className])));
        emit(OP_SET_FIELD); emit(inst); emit(vptrKey); emit(vptrReg);
        std::vector<std::string> chain;
        std::unordered_set<std::string> seen;
        std::string cur = className;
        while (!cur.empty() && seen.insert(cur).second) {
            chain.push_back(cur);
            auto bit = classBases.find(cur);
            cur = (bit == classBases.end()) ? "" : bit->second;
        }
        std::unordered_map<std::string, uint8_t> vtable;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            auto mit = classMethods.find(*it);
            if (mit != classMethods.end())
                for (const auto& mkv : mit->second) vtable[mkv.first] = mkv.second;
        }
        for (const auto& kv : vtable) {
            uint8_t keyIdx = addStringConstant(kv.first);
            uint8_t vReg = allocReg();
            emit(OP_LOAD_CONST); emit(vReg); emit(addConstant(Value::fromInt(kv.second)));
            emit(OP_SET_FIELD); emit(inst); emit(keyIdx); emit(vReg);
        }
        size_t savedPos = pos;
        for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
            auto fit = classFieldInits.find(*it);
            if (fit == classFieldInits.end()) continue;
            for (const auto& fi : fit->second) {
                uint8_t keyIdx = addStringConstant(fi.name);
                uint8_t valReg;
                if (fi.start < fi.end) {
                    pos = fi.start;
                    valReg = parseExpression();
                    pos = fi.end;
                } else {
                    valReg = allocReg();
                    emit(OP_LOAD_CONST); emit(valReg); emit(addConstant(Value::fromNil()));
                }
                emit(OP_SET_FIELD); emit(inst); emit(keyIdx); emit(valReg);
            }
        }
        pos = savedPos;
        return inst;
    }

    // 索引/成员后缀：base[i] / base["k"] / base.field（数组下标 / 字典键 / 点成员）
    uint8_t parseIndexPostfix(uint8_t base) {
        while (peek().kind == TokenKind::LBRACKET || peek().kind == TokenKind::DOT) {
            if (peek().kind == TokenKind::DOT) {
                // 字典成员访问：base.field → GET_FIELD
                nextToken(); // 消费 '.'
                if (peek().kind != TokenKind::IDENTIFIER) break;
                std::string field = nextToken().text;
                uint8_t receiver = base;
                uint8_t keyIdx = addStringConstant(field);
                // 方法调用：base.method(args) -> 按接收者实际类型的虚表动态分派
                if (peek().kind == TokenKind::LPAREN) {
                    nextToken(); // 消费 '('
                    emit(OP_PUSH); emit(receiver);
                    uint8_t argc = 1;
                    while (peek().kind != TokenKind::RPAREN && peek().kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        argc++;
                        if (peek().kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    uint8_t callDst = allocReg();
                    emit(OP_INVOKE_VIRTUAL);
                    emit(callDst); emit(receiver); emit(static_cast<uint8_t>(keyIdx)); emit(argc);
                    base = callDst;
                } else {
                    uint8_t dst = allocReg();
                    emit(OP_GET_FIELD);
                    emit(dst);
                    emit(base);
                    emit(static_cast<uint8_t>(keyIdx));
                    base = dst;
                }
                continue;
            }
            nextToken(); // 消费 '['
            if (peek().kind == TokenKind::STRING) {
                // 字典字段访问：m["k"]
                std::string key = nextToken().text;
                if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
                uint8_t keyIdx = addStringConstant(key);
                uint8_t dst = allocReg();
                emit(OP_GET_FIELD);
                emit(dst);
                emit(base);
                emit(static_cast<uint8_t>(keyIdx));
                base = dst;
            } else {
                uint8_t idxReg = parseExpression();
                if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
                uint8_t dst = allocReg();
                emit(OP_GET_ELEM);
                emit(dst);
                emit(base);
                emit(idxReg);
                base = dst;
            }
        }
        return base;
    }

    // 列表字面量（前置 '[' 已消费）
    uint8_t parseListLiteral() {
        std::vector<uint8_t> elems;
        if (peek().kind != TokenKind::RBRACKET) {
            for (;;) {
                elems.push_back(parseExpression());
                if (peek().kind == TokenKind::COMMA) { nextToken(); continue; }
                break;
            }
        }
        if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }

        uint8_t arr = allocReg();
        uint8_t cap = allocReg();
        emit(OP_LOAD_CONST);
        emit(cap);
        emit(addConstant(Value::fromInt(static_cast<int64_t>(elems.size()))));
        emit(OP_NEW_ARRAY);
        emit(arr);
        emit(cap);

        for (size_t i = 0; i < elems.size(); ++i) {
            uint8_t idx = allocReg();
            emit(OP_LOAD_CONST);
            emit(idx);
            emit(addConstant(Value::fromInt(static_cast<int64_t>(i))));
            emit(OP_SET_ELEM);
            emit(arr);
            emit(idx);
            emit(elems[i]);
        }
        return arr;
    }

    // 字典字面量（前置 '{' 已消费）
    uint8_t parseMapLiteral() {
        uint8_t map = allocReg();
        emit(OP_NEW_OBJECT);
        emit(map);
        if (peek().kind != TokenKind::RBRACE) {
            for (;;) {
                if (peek().kind != TokenKind::STRING) {
                    // 容错：跳过非字符串键
                    nextToken();
                    if (peek().kind == TokenKind::COLON) nextToken();
                    if (peek().kind == TokenKind::COMMA) { nextToken(); continue; }
                    break;
                }
                std::string key = nextToken().text;
                if (nextToken().kind != TokenKind::COLON) { /* 容错 */ }
                uint8_t val = parseExpression();
                uint8_t keyIdx = addStringConstant(key);
                emit(OP_SET_FIELD);
                emit(map);
                emit(static_cast<uint8_t>(keyIdx));
                emit(val);
                if (peek().kind == TokenKind::COMMA) { nextToken(); continue; }
                break;
            }
        }
        if (nextToken().kind != TokenKind::RBRACE) { /* 容错 */ }
        return map;
    }

    inline uint8_t parseBuiltinCall(const std::string& name) {
        // 特殊处理 make(chan T, size)
        if (name == "make") {
            Token first = peek();
            if (first.kind == TokenKind::CHAN) {
                // make(chan T, size) - 跳过 chan T，只解析 size
                nextToken(); // consume chan
                Token typeTok = nextToken(); // consume T (e.g. int, string)
                Token comma = nextToken(); // consume ,
                uint8_t sizeReg = parseExpression(); // parse size
                // 跳过 RPAREN
                nextToken();
                uint8_t dst = allocReg();
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(sizeReg);
                return dst;
            }
        }

        // 已读取 '('，解析实参列表
        std::vector<uint8_t> argRegs;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        if (name == "move" && argRegs.size() == 1) return argRegs[0];
        uint8_t dst = allocReg();
        if (name == "len" && argRegs.size() >= 1) {
            emit(OP_LEN);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "has" && argRegs.size() >= 2) {
            emit(OP_HAS);
            emit(dst);
            emit(argRegs[0]);
            // 第二个参数是 key，但 OP_HAS 需要从 constants 取
            // 简化：直接用第二个参数
        } else if (name == "append" && argRegs.size() >= 2) {
            emit(OP_APPEND);
            emit(dst);
            emit(argRegs[0]);
            emit(argRegs[1]);
        } else if (name == "make" && argRegs.size() >= 1) {
            // make([]T, len, cap) 或 make(chan T, size)
            // 检查第一个参数是否是 "chan" 关键字（chan 类型的参数 0 是字符串 "chan"）
            bool isChan = false;
            if (pos >= 2 && tokens[pos - 2].kind == TokenKind::CHAN) {
                isChan = true;
            }
            if (isChan) {
                // make(chan T, size) -> CHAN_MAKE dst size
                uint8_t sizeReg = (argRegs.size() >= 3) ? argRegs[2] : allocReg();
                if (argRegs.size() < 3) {
                    // 如果只有 chan T 两个参数，size 默认 0
                    emit(OP_LOAD_CONST); emit(sizeReg);
                    emit(addConstant(Value::fromInt(0)));
                }
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(sizeReg);
            } else if (argRegs.size() >= 2) {
                emit(OP_SLICE_MAKE);
                emit(dst);
                emit(argRegs[1]); // len
                emit(argRegs.size() >= 3 ? argRegs[2] : argRegs[1]); // cap
            } else {
                emit(OP_CHAN_MAKE);
                emit(dst);
                emit(argRegs[0]); // size
            }
        } else if (name == "panic" && argRegs.size() >= 1) {
            emit(OP_PANIC);
            emit(argRegs[0]);
            return 0; // panic 不返回
        } else if (name == "recover") {
            emit(OP_RECOVER);
            emit(dst);
        } else if (name == "new") {
            // new(Type) - 创建零值对象
            emit(OP_STRUCT_NEW);
            emit(dst);
            emit(0); // 0 个字段
        } else if (name == "delete" && argRegs.size() >= 2) {
            // delete(map, key) - 简化实现
            // 暂不实现
        } else if (name == "cap" && argRegs.size() >= 1) {
            // cap(slice) - 返回容量
            emit(OP_LEN); // 简化：用 len 代替 cap
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "int" && argRegs.size() >= 1) {
            // int(x) 类型转换：float->int
            emit(OP_FLOAT_TO_INT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "float64" && argRegs.size() >= 1) {
            // float64(x) 类型转换：int->float
            emit(OP_INT_TO_FLOAT);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "string" && argRegs.size() >= 1) {
            // string(x) 类型转换：float->string
            emit(OP_FLOAT_TO_STRING);
            emit(dst);
            emit(argRegs[0]);
        } else if (name == "bool" && argRegs.size() >= 1) {
            emit(OP_NOT);
            emit(dst);
            emit(argRegs[0]);
            emit(OP_NOT);
            emit(dst);
            emit(dst);
        } else {
            // 未知内置函数，生成 nil
            emit(OP_LOAD_CONST);
            emit(dst);
            emit(addConstant(Value::fromNil()));
        }
        return dst;
    }

    inline uint8_t parseCall(const std::string& /*calleeName*/, uint8_t calleeFn) {
        // 已读取 '('，解析实参列表
        std::vector<uint8_t> argRegs;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        // 按从左到右顺序压栈（被调者按 LIFO 弹出，得到正确顺序）
        for (size_t i = 0; i < argRegs.size(); i++) {
            emit(OP_PUSH);
            emit(argRegs[i]);
        }

        uint8_t dst = allocReg();
        emit(OP_CALL);
        emit(dst);
        emit(calleeFn);
        emit(static_cast<uint8_t>(argRegs.size()));
        return dst;
    }

    // 调用闭包变量：closureReg 已包含闭包对象
    inline uint8_t parseClosureCall(uint8_t closureReg) {
        std::vector<uint8_t> argRegs;
        Token t = nextToken();
        if (t.kind != TokenKind::RPAREN) {
            restorePos(savePos() - 1);
            while (true) {
                uint8_t argReg = parseExpression();
                argRegs.push_back(argReg);
                Token sep = nextToken();
                if (sep.kind == TokenKind::RPAREN) break;
                if (sep.kind != TokenKind::COMMA) break;
            }
        }

        for (size_t i = 0; i < argRegs.size(); i++) {
            emit(OP_PUSH);
            emit(argRegs[i]);
        }

        uint8_t dst = allocReg();
        emit(OP_CALL_CLOSURE);
        emit(dst);
        emit(closureReg);
        emit(static_cast<uint8_t>(argRegs.size()));
        return dst;
    }

    inline uint8_t parseTerm() {
        uint8_t left = parseFactor();
        while (true) {
            size_t sp = savePos();
            Token tok = nextToken();

            if (tok.kind == TokenKind::STAR || tok.kind == TokenKind::SLASH) {
                uint8_t right = parseFactor();
                uint8_t result = allocReg();
                emit(tok.kind == TokenKind::STAR ? OP_MUL_FLOAT : OP_DIV_FLOAT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else if (tok.kind == TokenKind::PERCENT) {
                uint8_t right = parseFactor();
                uint8_t result = allocReg();
                emit(OP_MOD_INT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else {
                restorePos(sp);
                return left;
            }
        }
    }

    inline uint8_t parseComparison() {
        uint8_t left = parseAdditive();
        size_t sp = savePos();
        Token tok = nextToken();

        Opcode op = OP_NOP;
        switch (tok.kind) {
            case TokenKind::LT: op = OP_LT; break;
            case TokenKind::LE: op = OP_LE; break;
            case TokenKind::GT: op = OP_GT; break;
            case TokenKind::GE: op = OP_GE; break;
            case TokenKind::EQ: op = OP_EQ; break;
            case TokenKind::NE: op = OP_NE; break;
            default: break;
        }

        if (op != OP_NOP) {
            uint8_t right = parseAdditive();
            uint8_t result = allocReg();
            emit(op);
            emit(result);
            emit(left);
            emit(right);
            return result;
        } else {
            restorePos(sp);
            return left;
        }
    }

    inline uint8_t parseAdditive() {
        uint8_t left = parseTerm();
        while (true) {
            size_t sp = savePos();
            Token tok = nextToken();
            if (tok.kind == TokenKind::PLUS || tok.kind == TokenKind::MINUS) {
                uint8_t right = parseTerm();
                uint8_t result = allocReg();
                emit(tok.kind == TokenKind::PLUS ? OP_ADD_FLOAT : OP_SUB_FLOAT);
                emit(result);
                emit(left);
                emit(right);
                left = result;
            } else {
                restorePos(sp);
                return left;
            }
        }
    }

    // 三元运算符：cond ? then : else（最低优先级）
    inline uint8_t parseTernary() {
        uint8_t cond = parseOr();
        if (peek().kind != TokenKind::QUESTION) return cond;
        nextToken(); // 消费 '?'
        uint8_t dst = allocReg();
        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t elseJump = bytecode.size() - 2;
        uint8_t thenReg = parseExpression();
        emit(OP_MOVE);
        emit(dst);
        emit(thenReg);
        emitJump(OP_JUMP);
        size_t endJump = bytecode.size() - 2;
        patchJump(elseJump);
        if (nextToken().kind != TokenKind::COLON) { /* 容错 */ }
        uint8_t elseReg = parseExpression();
        emit(OP_MOVE);
        emit(dst);
        emit(elseReg);
        patchJump(endJump);
        return dst;
    }

    inline uint8_t parseExpression() {
        return parseTernary();
    }

    inline uint8_t parseOr() {
        uint8_t left = parseAnd();
        size_t sp = savePos();
        Token tok = nextToken();
        if (tok.kind == TokenKind::OR) {
            uint8_t right = parseAnd();
            uint8_t result = allocReg();
            emit(OP_OR);
            emit(result);
            emit(left);
            emit(right);
            return result;
        }
        restorePos(sp);
        return left;
    }

    inline uint8_t parseAnd() {
        uint8_t left = parseNot();
        size_t sp = savePos();
        Token tok = nextToken();
        if (tok.kind == TokenKind::AND) {
            uint8_t right = parseNot();
            uint8_t result = allocReg();
            emit(OP_AND);
            emit(result);
            emit(left);
            emit(right);
            return result;
        }
        restorePos(sp);
        return left;
    }

    inline uint8_t parseNot() {
        Token tok = nextToken();
        if (tok.kind == TokenKind::NOT) {
            uint8_t v = parseNot();
            uint8_t result = allocReg();
            emit(OP_NOT);
            emit(result);
            emit(v);
            return result;
        }
        if (tok.kind == TokenKind::CHAN_RECEIVE) {
            uint8_t chanReg = parseNot();
            uint8_t result = allocReg();
            emit(OP_CHAN_RECV);
            emit(result);
            emit(chanReg);
            return result;
        }
        if (tok.kind == TokenKind::AMPERSAND) { // 借用标注零开销透传
            if (peek().kind == TokenKind::IDENTIFIER && peek().text == "mut") nextToken();
            return parseNot();
        }
        pos--;
        return parseComparison();
    }

    // ---- 语句解析 ----

    inline void parsePrint() {
        // 兼容 print expr; 与 print(expr); 两种写法
        Token t = nextToken();
        if (t.kind != TokenKind::LPAREN) {
            pos--; // 回退，表达式从当前 token 开始（无括号形式）
        }
        uint8_t reg = parseExpression();
        emit(OP_PRINT);
        emit(reg);
        Token after = nextToken();
        if (after.kind == TokenKind::RPAREN) {
            // 带括号形式：消费可选的 )
        } else {
            pos--;
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    // Go 风格短变量声明：x := expr
    inline void parseShortVarDecl(const std::string& name) {
        uint8_t valReg = parseExpression();
        storeToName(name, valReg);
    }

    // Go 风格 switch 语句
    inline void parseSwitch() {
        if (nextToken().kind != TokenKind::LPAREN) return;
        uint8_t cond = parseExpression();
        if (nextToken().kind != TokenKind::RPAREN) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        std::vector<size_t> exitJumps;
        std::vector<size_t> falseJumps;  // case 匹配失败时跳到下一个 case

        while (pos < tokens.size()) {
            Token tok = nextToken();
            if (tok.kind == TokenKind::RBRACE) break;
            if (tok.kind == TokenKind::END) break;

            if (tok.kind == TokenKind::CASE) {
                // patch 前一个 case 的 false jump 到此处
                for (size_t fj : falseJumps) {
                    patchJump(fj);
                }
                falseJumps.clear();

                uint8_t caseVal = parseExpression();
                if (nextToken().kind != TokenKind::COLON) pos--;

                uint8_t cmp = allocReg();
                emit(OP_EQ); emit(cmp); emit(cond); emit(caseVal);
                emit(OP_JUMP_IF_FALSE);
                emit(cmp);
                emit(0); emit(0);
                falseJumps.push_back(bytecode.size() - 2);

                parseBlockOrStatement();
                emitJump(OP_JUMP);
                exitJumps.push_back(bytecode.size() - 2);
            } else if (tok.kind == TokenKind::DEFAULT) {
                // patch 前一个 case 的 false jump 到 default
                for (size_t fj : falseJumps) {
                    patchJump(fj);
                }
                falseJumps.clear();

                if (nextToken().kind != TokenKind::COLON) pos--;
                parseBlockOrStatement();
            } else {
                pos--;
            }
        }

        // patch 所有剩余的 case false jump 到末尾（无 default 时跳到 exit）
        for (size_t fj : falseJumps) {
            patchJump(fj);
        }

        // patch 所有 exit jump 到末尾
        for (auto j : exitJumps) {
            patchJump(j);
        }
    }

    // Go 风格 defer 语句
    inline void parseDefer() {
        // defer 后跟函数调用
        Token tok = nextToken();
        if (tok.kind == TokenKind::IDENTIFIER) {
            Token peekTk = nextToken();
            if (peekTk.kind == TokenKind::LPAREN) {
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 解析参数列表并逐个 PUSH
                    Token p = peek();
                    while (p.kind != TokenKind::RPAREN && p.kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        p = peek();
                        if (p.kind == TokenKind::COMMA) { nextToken(); p = peek(); }
                    }
                    if (p.kind == TokenKind::RPAREN) nextToken(); // consume ')'
                    emit(OP_DEFER_PUSH);
                    emit(static_cast<uint8_t>(fn));
                } else {
                    // 未识别的函数，跳过参数列表
                    int depth = 1;
                    while (pos < tokens.size() && depth > 0) {
                        Token t = nextToken();
                        if (t.kind == TokenKind::LPAREN) depth++;
                        else if (t.kind == TokenKind::RPAREN) depth--;
                        else if (t.kind == TokenKind::END) break;
                    }
                }
            }
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    // Go 风格 struct 定义
    inline void parseStructDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        // 收集字段名
        std::vector<std::string> fields;
        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) return;
            if (t.kind == TokenKind::IDENTIFIER) {
                fields.push_back(t.text);
            }
        }

        // 注册为函数（构造器）
        std::string fullName = "struct_" + nameTok.text;
        uint8_t idx = static_cast<uint8_t>(functions.size());
        FunctionInfo info;
        info.name = fullName;
        info.entry = static_cast<uint16_t>(bytecode.size());
        info.arity = 0;
        functions.push_back(info);
        functionIndex[nameTok.text] = idx;

        // 生成 struct_new 指令
        emit(OP_STRUCT_NEW);
        emit(0); // dst (返回值)
        emit(static_cast<uint8_t>(fields.size()));
        for (const auto& f : fields) {
            emit(addStringConstant(f));
        }
        emit(OP_RETURN);
        emit(0);

        info.nlocals = 0;
        functions[idx] = info;
    }

    // Go 风格 type 定义（简化为类型别名）
    inline void parseTypeDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        // 跳过类型定义（暂不实现完整类型系统）
        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::SEMICOLON || t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) break;
        }
    }

    // Go 风格 interface 定义（简化）
    inline void parseInterfaceDef() {
        Token nameTok = nextToken();
        if (nameTok.kind != TokenKind::IDENTIFIER) return;
        if (nextToken().kind != TokenKind::LBRACE) return;

        // 跳过方法签名
        while (pos < tokens.size()) {
            Token t = nextToken();
            if (t.kind == TokenKind::RBRACE) break;
            if (t.kind == TokenKind::END) break;
        }
    }

    // Go 风格 for range 循环
    inline void parseForRange() {
        if (nextToken().kind != TokenKind::LPAREN) return;

        // 解析变量列表：key, value := range collection
        std::vector<std::string> vars;
        Token t = nextToken();
        while (t.kind != TokenKind::RPAREN && t.kind != TokenKind::END) {
            if (t.kind == TokenKind::IDENTIFIER) {
                vars.push_back(t.text);
            }
            t = nextToken();
        }

        // 期望 := 或 =
        Token assign = nextToken();
        if (assign.kind != TokenKind::COLON_ASSIGN && assign.kind != TokenKind::ASSIGN) return;

        // range 后的集合
        uint8_t collectionReg = parseExpression();
        if (nextToken().kind != TokenKind::RPAREN) return;

        // 简化实现：遍历数组
        size_t loopStart = bytecode.size();
        // 生成索引
        uint8_t idxReg = allocReg();
        emit(OP_LOAD_CONST); emit(idxReg); emit(addConstant(Value::fromInt(0)));

        // 检查是否还有元素
        uint8_t lenReg = allocReg();
        emit(OP_LEN); emit(lenReg); emit(collectionReg);

        uint8_t cmp = allocReg();
        emit(OP_LT); emit(cmp); emit(idxReg); emit(lenReg);

        emit(OP_JUMP_IF_FALSE);
        emit(cmp);
        emit(0); emit(0);
        size_t exitJump = bytecode.size() - 2;

        // 获取当前元素
        if (vars.size() >= 1) {
            uint8_t elemReg = allocReg();
            emit(OP_GET_ELEM); emit(elemReg); emit(collectionReg); emit(idxReg);
            storeToName(vars[0], elemReg);
        }
        if (vars.size() >= 2) {
            storeToName(vars[1], idxReg);
        }

        // 递增索引
        uint8_t one = allocReg();
        emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
        uint8_t newIdx = allocReg();
        emit(OP_ADD_INT); emit(newIdx); emit(idxReg); emit(one);
        storeToName(vars.empty() ? "__idx" : vars[0] + "__idx", newIdx);

        // 回到循环开始
        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;

        patchJump(exitJump);
    }

    // Go 风格 panic/recover
    inline void parsePanic() {
        uint8_t valReg = parseExpression();
        emit(OP_PANIC);
        emit(valReg);
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseRecover() {
        uint8_t dst = allocReg();
        emit(OP_RECOVER);
        emit(dst);
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseVar() {
        Token name = nextToken();
        if (name.kind != TokenKind::IDENTIFIER) return;
        skipTypeAnnotation();
        if (nextToken().kind != TokenKind::ASSIGN) return;
        uint8_t valReg = parseExpression();

        int local = lookupLocal(name.text);
        if (scope.inFunction && local >= 0) {
            emit(OP_STORE_LOCAL);
            emit(valReg);
            emit(static_cast<uint8_t>(local));
        } else if (scope.inFunction) {
            // 函数内未声明为形参的 var：作为新局部变量
            uint8_t slot = declareLocal(name.text);
            emit(OP_STORE_LOCAL);
            emit(valReg);
            emit(slot);
        } else {
            emit(OP_STORE_GLOBAL);
            emit(valReg);
            emit(addStringConstant(name.text));
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseReturn() {
        Token peek = nextToken();
        if (peek.kind == TokenKind::SEMICOLON || peek.kind == TokenKind::RBRACE ||
            peek.kind == TokenKind::END) {
            restorePos(savePos() - 1);
            uint8_t valReg = allocReg();
            emit(OP_LOAD_CONST);
            emit(valReg);
            emit(addConstant(Value::fromNil()));
            emit(OP_RETURN);
            emit(valReg);
        } else {
            restorePos(savePos() - 1);
            uint8_t firstReg = parseExpression();
            Token sep = nextToken();
            if (sep.kind == TokenKind::COMMA) {
                // 多返回值：return a, b, c
                std::vector<uint8_t> vals;
                vals.push_back(firstReg);
                while (true) {
                    uint8_t r = parseExpression();
                    vals.push_back(r);
                    Token next = nextToken();
                    if (next.kind != TokenKind::COMMA) {
                        if (next.kind != TokenKind::SEMICOLON) pos--;
                        break;
                    }
                }
                // 打包为数组（通过 OP_MULTI_RETURN）
                uint8_t countReg = allocReg();
                emit(OP_LOAD_CONST);
                emit(countReg);
                emit(addConstant(Value::fromInt(static_cast<int>(vals.size()))));
                // 将每个值 PUSH 到栈上
                for (uint8_t r : vals) {
                    emit(OP_PUSH);
                    emit(r);
                }
                uint8_t dstReg = allocReg();
                emit(OP_MULTI_RETURN);
                emit(dstReg);
                emit(static_cast<uint8_t>(vals.size()));
                emit(OP_RETURN);
                emit(dstReg);
            } else {
                if (sep.kind != TokenKind::SEMICOLON) pos--;
                emit(OP_RETURN);
                emit(firstReg);
            }
        }
    }

    inline void parseIf() {
        // 括号可选：if cond { ... } 或 if (cond) { ... }
        Token peekTk = peek();
        if (peekTk.kind == TokenKind::LPAREN) nextToken(); // 消费 '('
        uint8_t cond = parseExpression();
        Token after = peek();
        if (after.kind == TokenKind::RPAREN) nextToken(); // 消费 ')'

        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t thenJump = bytecode.size() - 2;

        parseBlockOrStatement(); // then 分支：{ ... } 或单条语句

        emitJump(OP_JUMP);
        size_t elseJump = bytecode.size() - 2;
        patchJump(thenJump);

        Token tok = nextToken();
        if (tok.kind == TokenKind::ELSE) {
            parseBlockOrStatement(); // else 分支：{ ... } 或单条语句
        } else {
            pos--; // 回退，交给外层继续解析
        }

        patchJump(elseJump);
    }

    inline void parseWhile() {
        size_t loopStart = bytecode.size();
        // 括号可选：while cond { ... } 或 while (cond) { ... }
        Token peekTk = peek();
        if (peekTk.kind == TokenKind::LPAREN) nextToken(); // 消费 '('
        uint8_t cond = parseExpression();
        Token after = peek();
        if (after.kind == TokenKind::RPAREN) nextToken(); // 消费 ')'

        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t exitJump = bytecode.size() - 2;

        loopStack_.push_back({loopStart, exitJump, {}});
        parseBlockOrStatement(); // 循环体
        LoopInfo li = loopStack_.back();
        loopStack_.pop_back();

        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;

        patchJump(exitJump);
        // patch 所有 break 跳转到 exit 之后
        for (size_t bp : li.breakPatches) {
            size_t target = bytecode.size();
            bytecode[bp] = target & 0xFF;
            bytecode[bp + 1] = (target >> 8) & 0xFF;
        }
    }

    inline void parseFor() {
        // Peek ahead to detect: for x := range collection { ... }
        // or for k, v := range collection { ... }
        size_t sp = savePos();
        Token first = nextToken();

        if (first.kind == TokenKind::IDENTIFIER) {
            Token afterIdent = nextToken();
            if (afterIdent.kind == TokenKind::COLON_ASSIGN) {
                // for x := range collection { ... }
                Token rangeKw = nextToken();
                if (rangeKw.kind == TokenKind::RANGE) {
                    parseForRangeGo(first.text, {});
                    return;
                }
            } else if (afterIdent.kind == TokenKind::COMMA) {
                // for k, v := range collection { ... }
                std::vector<std::string> vars = {first.text};
                Token nextVar = nextToken();
                if (nextVar.kind == TokenKind::IDENTIFIER) {
                    vars.push_back(nextVar.text);
                    Token sep = nextToken();
                    if (sep.kind == TokenKind::COLON_ASSIGN) {
                        Token rk = nextToken();
                        if (rk.kind == TokenKind::RANGE) {
                            parseForRangeGo(vars[0], {vars.begin() + 1, vars.end()});
                            return;
                        }
                    }
                }
            }
        }

        // Standard for (init; cond; update) loop
        restorePos(sp);
        Token firstTk = peek();
        bool hasParen = (firstTk.kind == TokenKind::LPAREN);
        if (hasParen) nextToken(); // 消费 '('
        parseStatement();                                    // init（自带 ';'）
        size_t loopStart = bytecode.size();
        uint8_t cond = parseExpression();
        if (nextToken().kind != TokenKind::SEMICOLON) pos--; // ';'
        size_t updateStart = bytecode.size();
        parseStatement();                                    // update（停在 ')' 或 '{'）
        std::vector<uint8_t> updateCode(bytecode.begin() + updateStart, bytecode.end());
        bytecode.resize(updateStart);
        if (hasParen) {
            if (nextToken().kind != TokenKind::RPAREN) pos--; // ')'
        }
        emit(OP_JUMP_IF_FALSE);
        emit(cond);
        emit(0);
        emit(0);
        size_t exitJump = bytecode.size() - 2;
        loopStack_.push_back({loopStart, exitJump, {}});
        parseBlockOrStatement();                             // body
        LoopInfo li = loopStack_.back();
        loopStack_.pop_back();
        bytecode.insert(bytecode.end(), updateCode.begin(), updateCode.end());
        emitJump(OP_LOOP);
        size_t loopJump = bytecode.size() - 2;
        size_t loopDist = bytecode.size() - loopStart;
        bytecode[loopJump] = loopDist & 0xFF;
        bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
        patchJump(exitJump);
        // patch 所有 break 跳转
        for (size_t bp : li.breakPatches) {
            size_t target = bytecode.size();
            bytecode[bp] = target & 0xFF;
            bytecode[bp + 1] = (target >> 8) & 0xFF;
        }
    }

    inline void parseForRangeGo(const std::string& firstVar, const std::vector<std::string>& extraVars) {
        // Already consumed: firstVar := range
        uint8_t collectionReg = parseExpression();
        if (nextToken().kind != TokenKind::LBRACE) return;

        // Allocate iterator register pair: iterReg + counterSlot
        uint8_t iterReg = allocReg();
        uint8_t counterSlot = allocReg();
        emit(OP_LOAD_CONST); emit(counterSlot); emit(addConstant(Value::fromInt(-1)));

        // Prepare iterator
        emit(OP_RANGE_PREP); emit(iterReg); emit(collectionReg);

        // Loop start
        size_t loopStart = bytecode.size();

        bool hasKey = !extraVars.empty();
        if (hasKey) {
            // for k, v := range ...
            uint8_t keyReg = allocReg();
            uint8_t valReg = allocReg();
            emit(OP_RANGE_NEXT_KV); emit(keyReg); emit(valReg); emit(iterReg);
            size_t endJump = bytecode.size();
            emit(0); emit(0); // placeholder for endOffset
            // Store key and value
            storeToName(firstVar, keyReg);
            storeToName(extraVars[0], valReg);
            // Body
            loopStack_.push_back({loopStart, endJump, {}});
            parseBlockOrStatement();
            LoopInfo li = loopStack_.back();
            loopStack_.pop_back();
            // Loop back
            emitJump(OP_LOOP);
            size_t loopJump = bytecode.size() - 2;
            size_t loopDist = bytecode.size() - loopStart;
            bytecode[loopJump] = loopDist & 0xFF;
            bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
            // Patch end jump
            patchJump(endJump);
            for (size_t bp : li.breakPatches) {
                size_t target = bytecode.size();
                bytecode[bp] = target & 0xFF;
                bytecode[bp + 1] = (target >> 8) & 0xFF;
            }
        } else {
            // for v := range ...
            uint8_t valReg = allocReg();
            emit(OP_RANGE_NEXT); emit(valReg); emit(iterReg);
            size_t endJump = bytecode.size();
            emit(0); emit(0); // placeholder for endOffset
            // Store value
            storeToName(firstVar, valReg);
            // Body
            loopStack_.push_back({loopStart, endJump, {}});
            parseBlockOrStatement();
            LoopInfo li = loopStack_.back();
            loopStack_.pop_back();
            // Loop back
            emitJump(OP_LOOP);
            size_t loopJump = bytecode.size() - 2;
            size_t loopDist = bytecode.size() - loopStart;
            bytecode[loopJump] = loopDist & 0xFF;
            bytecode[loopJump + 1] = (loopDist >> 8) & 0xFF;
            // Patch end jump
            patchJump(endJump);
            for (size_t bp : li.breakPatches) {
                size_t target = bytecode.size();
                bytecode[bp] = target & 0xFF;
                bytecode[bp + 1] = (target >> 8) & 0xFF;
            }
        }
    }

    inline void parseBlock() {
        // 防御性终止：防止解析器回退逻辑缺陷导致的无限编译循环
        size_t _bg = 0;
        int depth = 1; // 进入本块时“{”已由调用方消费，深度从 1 起算
        while (pos < tokens.size()) {
            if (++_bg > tokens.size() * 16 + 64) break;
            Token tok = nextToken();
            if (tok.kind == TokenKind::LBRACE) {
                // 嵌套块：递归交给 parseStatement（其内部会再次调用 parseBlock，各自独立计深度）
                pos--;
                parseStatement();
            } else if (tok.kind == TokenKind::RBRACE) {
                depth--;
                if (depth <= 0) return; // 消费与本块匹配的 “}”，结束
                // 否则为某个内层块的 “}”，已消费，继续
            } else if (tok.kind == TokenKind::END) {
                return;
            } else {
                pos--; // 回退，由 parseStatement 处理
                parseStatement();
            }
        }
    }

    // 解析一个块或单条语句；若为 { ... }，parseBlock 会负责消费右花括号
    inline void parseBlockOrStatement() {
        Token tok = nextToken();
        if (tok.kind == TokenKind::LBRACE) {
            parseBlock();
        } else {
            pos--;
            parseStatement();
        }
    }

    static bool isCompoundAssign(TokenKind k) {
        return k == TokenKind::PLUS_ASSIGN || k == TokenKind::MINUS_ASSIGN ||
               k == TokenKind::STAR_ASSIGN || k == TokenKind::SLASH_ASSIGN;
    }

    static Opcode compoundToOp(TokenKind k, bool /*isFloat*/) {
        if (k == TokenKind::PLUS_ASSIGN) return OP_ADD_FLOAT;
        if (k == TokenKind::MINUS_ASSIGN) return OP_SUB_FLOAT;
        if (k == TokenKind::STAR_ASSIGN) return OP_MUL_FLOAT;
        if (k == TokenKind::SLASH_ASSIGN) return OP_DIV_FLOAT;
        return OP_ADD_FLOAT;
    }

    void storeToName(const std::string& name, uint8_t valReg) {
        int local = lookupLocal(name);
        if (scope.inFunction && local >= 0) {
            emit(OP_STORE_LOCAL); emit(valReg); emit(static_cast<uint8_t>(local));
        } else if (!scopeChain.empty()) {
            // 检查是否是外层作用域变量（upvalue）
            auto uv = lookupInChain(name);
            if (uv.found) {
                uint8_t uvIdx = addUpvalue(static_cast<uint8_t>(uv.scopeDepth), uv.slot, true);
                emit(OP_STORE_UPVALUE); emit(uvIdx); emit(valReg);
            } else if (scope.inFunction) {
                uint8_t slot = declareLocal(name);
                emit(OP_STORE_LOCAL); emit(valReg); emit(slot);
            } else {
                emit(OP_STORE_GLOBAL); emit(valReg); emit(addStringConstant(name));
            }
        } else if (scope.inFunction) {
            uint8_t slot = declareLocal(name);
            emit(OP_STORE_LOCAL); emit(valReg); emit(slot);
        } else {
            emit(OP_STORE_GLOBAL); emit(valReg); emit(addStringConstant(name));
        }
    }

    void parseCompoundAssign(const std::string& name, TokenKind opKind) {
        // 注意：调用方（parseStatement 的 IDENTIFIER 分支）已消费复合赋值符
        uint8_t cur = allocReg();
        int local = lookupLocal(name);
        if (scope.inFunction && local >= 0) {
            emit(OP_LOAD_LOCAL); emit(cur); emit(static_cast<uint8_t>(local));
        } else {
            emit(OP_LOAD_GLOBAL); emit(cur); emit(addStringConstant(name));
        }
        uint8_t rhs = parseExpression();
        uint8_t dst = allocReg();
        emit(compoundToOp(opKind, false)); emit(dst); emit(cur); emit(rhs);
        storeToName(name, dst);
    }

    void parseIndexAssignment(const std::string& name) {
        // 注意：调用方（parseStatement 的 IDENTIFIER 分支）已消费 '['
        uint8_t base = allocReg();
        int local = lookupLocal(name);
        if (scope.inFunction && local >= 0) {
            emit(OP_LOAD_LOCAL); emit(base); emit(static_cast<uint8_t>(local));
        } else {
            emit(OP_LOAD_GLOBAL); emit(base); emit(addStringConstant(name));
        }
        bool isMap = false;
        uint8_t keyIdx = 0;
        uint8_t idxReg = 0;
        if (peek().kind == TokenKind::STRING) {
            isMap = true;
            std::string key = nextToken().text;
            keyIdx = addStringConstant(key);
        } else {
            idxReg = parseExpression();
        }
        if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
        TokenKind opKind = nextToken().kind; // '=' 或复合赋值
        uint8_t val;
        if (isCompoundAssign(opKind)) {
            uint8_t cur = allocReg();
            if (isMap) {
                emit(OP_GET_FIELD); emit(cur); emit(base); emit(keyIdx);
            } else {
                emit(OP_GET_ELEM); emit(cur); emit(base); emit(idxReg);
            }
            uint8_t rhs = parseExpression();
            uint8_t dst = allocReg();
            emit(compoundToOp(opKind, false)); emit(dst); emit(cur); emit(rhs);
            val = dst;
        } else {
            val = parseExpression();
        }
        if (isMap) {
            emit(OP_SET_FIELD); emit(base); emit(keyIdx); emit(val);
        } else {
            emit(OP_SET_ELEM); emit(base); emit(idxReg); emit(val);
        }
    }

    // 7.7 成员赋值（支持任意深度链式访问）：
    //   obj.x = v          obj.x += v
    //   obj.a.b = v        obj.a.b += v
    //   obj.x[idx] = v     obj.x["k"] += v
    //   obj.a.b[idx] = v   ...
    // 调用方已消费首个 '.'，pos 位于第一个成员名。
    void parseMemberAssignment(const std::string& name) {
        uint8_t base = allocReg();
        int local = lookupLocal(name);
        if (scope.inFunction && local >= 0) {
            emit(OP_LOAD_LOCAL); emit(base); emit(static_cast<uint8_t>(local));
        } else {
            emit(OP_LOAD_GLOBAL); emit(base); emit(addStringConstant(name));
        }

        // 访问链的一步：成员(字符串键) 或 下标(整数/字符串键)
        struct Step { bool isMember; uint8_t fieldIdx; uint8_t idxReg; };
        std::vector<Step> steps;

        auto readMemberName = [&]() -> bool {
            Token m = nextToken();
            if (m.kind != TokenKind::IDENTIFIER) return false;
            Step s; s.isMember = true; s.fieldIdx = addStringConstant(m.text); s.idxReg = 0;
            steps.push_back(s);
            return true;
        };

        if (!readMemberName()) return; // 第一个成员名（必需）

        TokenKind opKind = TokenKind::ASSIGN;
        bool done = false;
        while (!done) {
            Token n = nextToken();
            if (n.kind == TokenKind::DOT) {
                if (!readMemberName()) return;
            } else if (n.kind == TokenKind::LBRACKET) {
                Step s; s.isMember = false; s.idxReg = 0;
                if (peek().kind == TokenKind::STRING) {
                    s.isMember = true; // 字符串键 → 仍走 GET/SET_FIELD（MapObject 按字符串键）
                    s.fieldIdx = addStringConstant(nextToken().text);
                } else {
                    s.idxReg = parseExpression();
                }
                if (nextToken().kind != TokenKind::RBRACKET) { /* 容错 */ }
                steps.push_back(s);
            } else {
                opKind = n.kind; // '=' 或复合赋值 → 针对末级访问步赋值
                done = true;
            }
        }

        // 导航到倒数第二个容器（即末级目标的宿主）
        uint8_t cur = base;
        for (size_t i = 0; i + 1 < steps.size(); ++i) {
            uint8_t nxt = allocReg();
            Step& s = steps[i];
            if (s.isMember) {
                emit(OP_GET_FIELD); emit(nxt); emit(cur); emit(s.fieldIdx);
            } else {
                emit(OP_GET_ELEM); emit(nxt); emit(cur); emit(s.idxReg);
            }
            cur = nxt;
        }

        Step& last = steps.back();
        uint8_t val;
        if (isCompoundAssign(opKind)) {
            // 读取末级当前值 → 运算 → 写回
            uint8_t curVal = allocReg();
            if (last.isMember) {
                emit(OP_GET_FIELD); emit(curVal); emit(cur); emit(last.fieldIdx);
            } else {
                emit(OP_GET_ELEM); emit(curVal); emit(cur); emit(last.idxReg);
            }
            uint8_t rhs = parseExpression();
            uint8_t dst = allocReg();
            emit(compoundToOp(opKind, false)); emit(dst); emit(curVal); emit(rhs);
            val = dst;
        } else {
            val = parseExpression();
        }

        if (last.isMember) {
            emit(OP_SET_FIELD); emit(cur); emit(last.fieldIdx); emit(val);
        } else {
            emit(OP_SET_ELEM); emit(cur); emit(last.idxReg); emit(val);
        }
    }

    void parseInputStatement() {
        // input; / input x; 或直接 input("prompt")（读入并丢弃）
        Token nxt = nextToken();
        if (nxt.kind == TokenKind::IDENTIFIER) {
            uint8_t dst = allocReg();
            emit(OP_INPUT); emit(dst);
            int local = lookupLocal(nxt.text);
            if (scope.inFunction && local >= 0) {
                emit(OP_STORE_LOCAL); emit(dst); emit(static_cast<uint8_t>(local));
            } else if (scope.inFunction) {
                uint8_t slot = declareLocal(nxt.text);
                emit(OP_STORE_LOCAL); emit(dst); emit(slot);
            } else {
                emit(OP_STORE_GLOBAL); emit(dst); emit(addStringConstant(nxt.text));
            }
        } else {
            if (nxt.kind == TokenKind::LPAREN) {
                // 跳过 input("prompt") 的提示参数
                int depth = 1;
                while (pos < tokens.size() && depth > 0) {
                    Token t = nextToken();
                    if (t.kind == TokenKind::LPAREN) depth++;
                    else if (t.kind == TokenKind::RPAREN) depth--;
                    else if (t.kind == TokenKind::END) break;
                }
            }
            uint8_t dst = allocReg();
            emit(OP_INPUT); emit(dst); // 读入并丢弃
        }
        if (nextToken().kind != TokenKind::SEMICOLON) pos--;
    }

    inline void parseStatement() {
        Token tok = nextToken();

        if (tok.kind == TokenKind::PRINT) {
            parsePrint();
        } else if (tok.kind == TokenKind::VAR || tok.kind == TokenKind::CONST ||
                   (tok.kind == TokenKind::IDENTIFIER &&
                    (tok.text == "own" || tok.text == "weak") &&
                    peek().kind == TokenKind::IDENTIFIER)) {
            parseVar();
        } else if (tok.kind == TokenKind::IF) {
            parseIf();
        } else if (tok.kind == TokenKind::WHILE) {
            parseWhile();
        } else if (tok.kind == TokenKind::FOR) {
            parseFor();
        } else if (tok.kind == TokenKind::FUNC) {
            parseFunctionDef();
        } else if (tok.kind == TokenKind::IMPORT) {
            // import 语句由 Interpreter 预处理阶段处理，编译器跳过
            // 跳过 import "module_name";
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON) pos++;
            if (pos < tokens.size()) pos++; // 跳过 ;
        } else if (tok.kind == TokenKind::EXPORT) {
            // export 标记：跳过 export ident ;  整个语句
            // export 只是标记，不影响编译
            while (pos < tokens.size() && tokens[pos].kind != TokenKind::SEMICOLON) pos++;
            if (pos < tokens.size()) pos++; // 跳过 ;
        } else if (tok.kind == TokenKind::CLASS || tok.kind == TokenKind::STRUCT) {
            parseClassDef();
        } else if (tok.kind == TokenKind::RETURN) {
            parseReturn();
        } else if (tok.kind == TokenKind::BREAK) {
            if (loopStack_.empty()) {
                reportError("'break' outside of loop");
            } else {
                // emit JUMP placeholder, 记录 patch 位置
                emit(OP_JUMP);
                emit(0); emit(0);
                loopStack_.back().breakPatches.push_back(bytecode.size() - 2);
            }
            if (nextToken().kind != TokenKind::SEMICOLON) pos--;
        } else if (tok.kind == TokenKind::CONTINUE) {
            if (loopStack_.empty()) {
                reportError("'continue' outside of loop");
            } else {
                emitJump(OP_LOOP);
                size_t contJump = bytecode.size() - 2;
                size_t loopDist = bytecode.size() - loopStack_.back().loopStart;
                bytecode[contJump] = loopDist & 0xFF;
                bytecode[contJump + 1] = (loopDist >> 8) & 0xFF;
            }
            if (nextToken().kind != TokenKind::SEMICOLON) pos--;
        } else if (tok.kind == TokenKind::LBRACE) {
            parseBlock();
        } else if (tok.kind == TokenKind::IDENTIFIER) {
            size_t sp = savePos();
            Token peek = nextToken();
            if (peek.kind == TokenKind::LPAREN) {
                if (tok.text == "len" || tok.text == "has" || tok.text == "append" ||
                    tok.text == "make" || tok.text == "panic" || tok.text == "recover" ||
                    tok.text == "new" || tok.text == "delete" || tok.text == "cap" ||
                    tok.text == "int" || tok.text == "float64" || tok.text == "string" || tok.text == "bool" ||
                    tok.text == "move") {
                    parseBuiltinCall(tok.text);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
                if (classMethods.count(tok.text)) {
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN) {
                        parseExpression();
                        if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    emitClassNew(tok.text);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
                int fn = lookupFunction(tok.text);
                if (fn >= 0) {
                    // 检查是否是闭包（有 upvalue）
                    bool hasUV = (fn >= 0 && fn < static_cast<int>(functionUpvalues.size()) && !functionUpvalues[fn].empty());
                    if (hasUV) {
                        restorePos(sp);
                        int local = lookupLocal(tok.text);
                        uint8_t reg;
                        if (local >= 0) {
                            reg = allocReg();
                            emit(OP_LOAD_LOCAL); emit(reg); emit(static_cast<uint8_t>(local));
                        } else {
                            reg = allocReg();
                            emit(OP_LOAD_GLOBAL); emit(reg); emit(addStringConstant(tok.text));
                        }
                        nextToken(); // consume '('
                        parseClosureCall(reg);
                    } else {
                        parseCall(tok.text, static_cast<uint8_t>(fn));
                    }
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
                restorePos(sp);
            } else if (peek.kind == TokenKind::CHAN_RECEIVE) {
                // ch <- val：channel 发送（<- 已被 peek 消费）
                uint8_t chanReg;
                int local = lookupLocal(tok.text);
                if (local >= 0) {
                    chanReg = allocReg();
                    emit(OP_LOAD_LOCAL); emit(chanReg); emit(static_cast<uint8_t>(local));
                } else {
                    chanReg = allocReg();
                    emit(OP_LOAD_GLOBAL); emit(chanReg); emit(addStringConstant(tok.text));
                }
                uint8_t valReg = parseExpression();
                emit(OP_CHAN_SEND); emit(chanReg); emit(valReg);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::LBRACKET) {
                // 嵌套后缀（如 arr[0].method() / m["k"].method()）走完整表达式解析
                size_t scan = pos;
                int depth = 1;
                while (scan < tokens.size() && depth > 0) {
                    if (tokens[scan].kind == TokenKind::LBRACKET) depth++;
                    else if (tokens[scan].kind == TokenKind::RBRACKET) depth--;
                    scan++;
                }
                if (scan < tokens.size() &&
                    (tokens[scan].kind == TokenKind::DOT || tokens[scan].kind == TokenKind::LBRACKET)) {
                    restorePos(sp - 1);
                    parseExpression();
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
                // 索引/字典赋值：a[i] = v 或 m["k"] = v
                parseIndexAssignment(tok.text);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::DOT) {
                // 检查是否是方法调用：obj.method(args)
                size_t dotPos = pos; // pos 当前在 DOT 之后
                Token memberName = nextToken();
                if (memberName.kind == TokenKind::IDENTIFIER && pos < tokens.size() && tokens[pos].kind == TokenKind::LPAREN) {
                    // 方法调用：obj.method(args)
                    // 1. 加载对象
                    uint8_t base = allocReg();
                    int local = lookupLocal(tok.text);
                    if (scope.inFunction && local >= 0) {
                        emit(OP_LOAD_LOCAL); emit(base); emit(static_cast<uint8_t>(local));
                    } else {
                        emit(OP_LOAD_GLOBAL); emit(base); emit(addStringConstant(tok.text));
                    }
                    // 2. 消费 '(' 并压入接收者
                    uint8_t methodIdx = addStringConstant(memberName.text);
                    nextToken();
                    emit(OP_PUSH); emit(base);
                    // 3. 解析参数
                    uint8_t argc = 1;
                    while (pos < tokens.size() && tokens[pos].kind != TokenKind::RPAREN && tokens[pos].kind != TokenKind::END) {
                        uint8_t argReg = parseExpression();
                        emit(OP_PUSH); emit(argReg);
                        argc++;
                        if (pos < tokens.size() && tokens[pos].kind == TokenKind::COMMA) nextToken();
                    }
                    nextToken(); // 消费 ')'
                    // 4. 虚表动态分派
                    uint8_t dst = allocReg();
                    emit(OP_INVOKE_VIRTUAL); emit(dst); emit(base); emit(methodIdx); emit(argc);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                } else {
                    // 不是方法调用，回退，走成员赋值
                    restorePos(dotPos - 1);
                    pos = dotPos; // 恢复到 DOT 之后的位置（memberName 之前）
                    parseMemberAssignment(tok.text);
                    if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                    return;
                }
            } else if (peek.kind == TokenKind::COMMA) {
                // 多返回值解构：a, b := func()
                std::vector<std::string> names;
                names.push_back(tok.text);
                while (true) {
                    Token nxt = nextToken();
                    if (nxt.kind == TokenKind::IDENTIFIER) names.push_back(nxt.text);
                    else { restorePos(savePos() - 1); break; }
                    Token sep = nextToken();
                    if (sep.kind != TokenKind::COMMA) {
                        restorePos(savePos() - 1);
                        break;
                    }
                }
                // 期望 :=
                Token assign = nextToken();
                if (assign.kind == TokenKind::COLON_ASSIGN) {
                    uint8_t valReg = parseExpression();
                    // 解包数组：对每个变量，GET_ELEM
                    for (size_t i = 0; i < names.size(); ++i) {
                        uint8_t idxReg = allocReg();
                        emit(OP_LOAD_CONST); emit(idxReg);
                        emit(addConstant(Value::fromInt(static_cast<int>(i))));
                        uint8_t elemReg = allocReg();
                        emit(OP_GET_ELEM); emit(elemReg); emit(valReg); emit(idxReg);
                        if (scope.inFunction) {
                            uint8_t slot = declareLocal(names[i]);
                            emit(OP_STORE_LOCAL); emit(elemReg); emit(slot);
                        } else {
                            emit(OP_STORE_GLOBAL); emit(elemReg); emit(addStringConstant(names[i]));
                        }
                    }
                }
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::COLON_ASSIGN) {
                // Go 风格短变量声明：x := expr
                parseShortVarDecl(tok.text);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::PLUS_PLUS) {
                // x++ 后缀递增
                int local = lookupLocal(tok.text);
                uint8_t cur = allocReg();
                if (scope.inFunction && local >= 0) {
                    emit(OP_LOAD_LOCAL); emit(cur); emit(static_cast<uint8_t>(local));
                } else {
                    emit(OP_LOAD_GLOBAL); emit(cur); emit(addStringConstant(tok.text));
                }
                uint8_t one = allocReg();
                emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
                uint8_t result = allocReg();
                emit(OP_ADD_FLOAT); emit(result); emit(cur); emit(one);
                storeToName(tok.text, result);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::MINUS_MINUS) {
                // x-- 后缀递减
                int local = lookupLocal(tok.text);
                uint8_t cur = allocReg();
                if (scope.inFunction && local >= 0) {
                    emit(OP_LOAD_LOCAL); emit(cur); emit(static_cast<uint8_t>(local));
                } else {
                    emit(OP_LOAD_GLOBAL); emit(cur); emit(addStringConstant(tok.text));
                }
                uint8_t one = allocReg();
                emit(OP_LOAD_CONST); emit(one); emit(addConstant(Value::fromInt(1)));
                uint8_t result = allocReg();
                emit(OP_SUB_FLOAT); emit(result); emit(cur); emit(one);
                storeToName(tok.text, result);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (isCompoundAssign(peek.kind)) {
                // 复合赋值：x += v 等
                parseCompoundAssign(tok.text, peek.kind);
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
                return;
            } else if (peek.kind == TokenKind::ASSIGN) {
                // 不回退：pos 已位于 '=' 之后的右值，交由下方 ASSIGN 分支解析
            } else {
                restorePos(sp);
            }

            if (peek.kind == TokenKind::ASSIGN) {
                uint8_t valReg = parseExpression();
                int local = lookupLocal(tok.text);
                if (scope.inFunction && local >= 0) {
                    emit(OP_STORE_LOCAL);
                    emit(valReg);
                    emit(static_cast<uint8_t>(local));
                } else if (scope.inFunction) {
                    uint8_t slot = declareLocal(tok.text);
                    emit(OP_STORE_LOCAL);
                    emit(valReg);
                    emit(slot);
                } else {
                    emit(OP_STORE_GLOBAL);
                    emit(valReg);
                    emit(addStringConstant(tok.text));
                }
                if (nextToken().kind != TokenKind::SEMICOLON) pos--;
            } else {
                pos--; // 非赋值用法，回退
            }
        } else if (tok.kind == TokenKind::INPUT) {
            parseInputStatement();
        } else if (tok.kind == TokenKind::SWITCH) {
            parseSwitch();
        } else if (tok.kind == TokenKind::DEFER) {
            parseDefer();
        } else if (tok.kind == TokenKind::STRUCT) {
            parseStructDef();
        } else if (tok.kind == TokenKind::TYPE) {
            parseTypeDef();
        } else if (tok.kind == TokenKind::INTERFACE) {
            parseInterfaceDef();
        } else if (tok.kind == TokenKind::GO) {
            Token fnTok = nextToken();
            if (fnTok.kind == TokenKind::IDENTIFIER) {
                int fn = lookupFunction(fnTok.text);
                if (fn >= 0) {
                    uint8_t argc = 0;
                    Token nxt = peek();
                    if (nxt.kind == TokenKind::LPAREN) {
                        nextToken();
                        Token p = peek();
                        while (p.kind != TokenKind::RPAREN && p.kind != TokenKind::END) {
                            uint8_t argReg = parseExpression();
                            emit(OP_PUSH); emit(argReg);
                            argc++;
                            p = peek();
                            if (p.kind == TokenKind::COMMA) { nextToken(); p = peek(); }
                        }
                        nextToken();
                    }
                    emit(OP_GO);
                    emit(static_cast<uint8_t>(fn));
                    emit(argc);
                }
            }
            Token end = peek();
            if (end.kind != TokenKind::SEMICOLON) pos--;
        } else if (tok.kind == TokenKind::CHAN) {
            // chan 类型声明（简化为 map）
            // ch := make(chan int, 10) 已通过 builtin 处理
        } else if (tok.kind == TokenKind::RANGE) {
            // range 在 for 中使用
        } else if (tok.kind == TokenKind::SEMICOLON) {
            // 空语句，忽略
        } else if (tok.kind == TokenKind::END) {
            // 文件结束，忽略
        } else {
            reportError("unexpected token '" + std::string(tok.text) + "' at statement level");
        }
    }

public:
    Compiler() : nextReg(0), pos(0) {}

    const std::vector<CompileError>& getErrors() const { return errors_; }
    int lookupFunctionPublic(const std::string& name) const { return lookupFunction(name); }

    inline bool compile(const std::string& src) {
        tokens = lexer.tokenize(src);
        pos = 0;
        nextReg = 0;
        bytecode.clear();
        constants.clear();
        functions.clear();
        functionIndex.clear();
        classMethods.clear();
        classBases.clear();
        classVTables.clear();
        classMethodArity.clear();
        classOverrides.clear();
        classIds.clear();
        classFieldInits.clear();
        scope = Scope{};
        errors_.clear();
        hasError_ = false;
        loopStack_.clear();

        // 防御性终止：防止顶层解析陷入无限循环
        size_t _cg = 0;
        while (pos < tokens.size()) {
            if (++_cg > tokens.size() * 16 + 64) {
                reportError("parse stuck in infinite loop, aborting");
                break;
            }
            parseStatement();
            if (hasError_) break;
            nextReg = 0;
        }

        if (!hasError_) validateClasses();
        emit(OP_HALT);
        return !hasError_;
    }

    // 编译期校验继承关系：基类必须已定义，且不能形成环
    inline void validateClasses() {
        for (const auto& kv : classBases) {
            const std::string& cls = kv.first;
            const std::string& base = kv.second;
            if (base.empty()) continue;
            if (!classMethods.count(base)) {
                reportError("Undefined base class '" + base + "' for class '" + cls + "'");
                continue;
            }
            std::unordered_set<std::string> seen;
            std::string cur = cls;
            while (!cur.empty()) {
                if (!seen.insert(cur).second) {
                    reportError("Cyclic inheritance detected involving class '" + cls + "'");
                    break;
                }
                auto it = classBases.find(cur);
                cur = (it == classBases.end()) ? "" : it->second;
            }
        }

        // 校验 override 声明并构建继承虚表（基类槽位 + 子类覆写）
        for (const auto& kv : classMethods) {
            const std::string& cls = kv.first;
            auto ovIt = classOverrides.find(cls);
            if (ovIt != classOverrides.end()) {
                for (const auto& method : ovIt->second) {
                    std::string base = classBases.count(cls) ? classBases[cls] : "";
                    std::string owner;
                    while (!base.empty()) {
                        auto mit = classMethods.find(base);
                        if (mit != classMethods.end() && mit->second.count(method)) {
                            owner = base;
                            break;
                        }
                        auto bit = classBases.find(base);
                        base = (bit == classBases.end()) ? "" : bit->second;
                    }
                    if (owner.empty()) {
                        reportError("override method '" + method + "' not found in base classes of '" + cls + "'");
                        continue;
                    }
                    uint8_t derivedArity = classMethodArity[cls][method];
                    uint8_t baseArity = classMethodArity[owner][method];
                    if (derivedArity != baseArity) {
                        reportError("override method '" + cls + "." + method + "' signature mismatch: expected "
                                    + std::to_string(baseArity) + " args, got " + std::to_string(derivedArity));
                    }
                }
            }
            std::vector<std::string> chain;
            std::unordered_set<std::string> seen;
            std::string cur = cls;
            while (!cur.empty() && seen.insert(cur).second) {
                chain.push_back(cur);
                auto bit = classBases.find(cur);
                cur = (bit == classBases.end()) ? "" : bit->second;
            }
            std::unordered_map<std::string, uint8_t> vtable;
            for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
                auto mit = classMethods.find(*it);
                if (mit != classMethods.end())
                    for (const auto& mkv : mit->second) vtable[mkv.first] = mkv.second;
            }
            classVTables[cls] = vtable;
        }
    }

    const std::vector<uint8_t>& getBytecode() const { return bytecode; }
    const std::vector<Value>& getConstants() const { return constants; }
    const std::vector<Token>& getTokens() const { return tokens; }

    // 暴露函数表供 VM 使用（5.2）
    const std::vector<FunctionInfo>& getFunctions() const { return functions; }

    // 10.3 反汇编：输出可读的字节码清单（opcode 助记符 + 操作数）
    void disassemble(std::ostream& out = std::cout) const {
        // 操作数宽度表：opcode -> 其后的 operand 字节数
        auto opsz = [](uint8_t op) -> int {
            switch (op) {
                case 0x00: return 0;  // NOP
                case 0x10: return 2;  // LOAD_CONST dst idx
                case 0x11: return 2;  // LOAD_GLOBAL dst nameIdx
                case 0x12: return 2;  // STORE_GLOBAL src nameIdx
                case 0x13: return 2;  // LOAD_LOCAL dst slot
                case 0x14: return 2;  // STORE_LOCAL src slot
                case 0x15: return 2;  // MOVE dst src
                case 0x20: return 3;  // ADD_INT dst a b
                case 0x21: return 3;  // SUB_INT
                case 0x22: return 3;  // MUL_INT
                case 0x23: return 3;  // DIV_INT
                case 0x24: return 3;  // MOD_INT
                case 0x25: return 2;  // NEG_INT dst src
                case 0x26: return 3;  // ADD_FLOAT
                case 0x27: return 3;  // SUB_FLOAT
                case 0x28: return 3;  // MUL_FLOAT
                case 0x29: return 3;  // DIV_FLOAT
                case 0x2A: return 2;  // NEG_FLOAT dst src
                case 0x30: return 3;  // EQ dst a b
                case 0x31: return 3;  // NE
                case 0x32: return 3;  // LT
                case 0x33: return 3;  // LE
                case 0x34: return 3;  // GT
                case 0x35: return 3;  // GE
                case 0x36: return 3;  // AND dst a b
                case 0x37: return 3;  // OR
                case 0x38: return 2;  // NOT dst src
                case 0x40: return 2;  // JUMP offset(2)
                case 0x41: return 3;  // JUMP_IF_TRUE reg offset(2)
                case 0x42: return 3;  // JUMP_IF_FALSE reg offset(2)
                case 0x43: return 2;  // LOOP offset(2)
                case 0x50: return 3;  // CALL dst fnIdx argc
                case 0x54: return 3;  // CALL_VALUE dst funcReg argc
                case 0x51: return 1;  // RETURN src
                case 0x52: return 1;  // PUSH src
                case 0x53: return 0;  // POP
                case 0x60: return 1;  // NEW_OBJECT dst
                case 0x61: return 3;  // GET_FIELD dst objReg nameIdx
                case 0x62: return 3;  // SET_FIELD objReg nameIdx valReg
                case 0x63: return 2;  // NEW_ARRAY dst capReg
                case 0x64: return 3;  // GET_ELEM dst arrReg idxReg
                case 0x65: return 3;  // SET_ELEM arrReg idxReg valReg
                case 0x66: return 2;  // LEN dst objReg
                case 0x70: return 1;  // PRINT src
                case 0x71: return 1;  // INPUT dst
                case 0x72: return 0;  // HALT
                case 0x80: return 3;  // CONCAT dst a b
                case 0x81: return 3;  // INDEX dst objReg idxReg
                case 0x90: return 3;  // HAS dst mapReg keyReg
                // Go 风格特性 (0xA0+)
                case 0xA0: return 1;  // PANIC src
                case 0xA1: return 0;  // RECOVER
                case 0xA2: return 1;  // DEFER_PUSH src
                case 0xA3: return 0;  // DEFER_POP
                case 0xA4: return 2;  // GO fnIdx argc
                case 0xA5: return 2;  // CHAN_MAKE dst size
                case 0xA6: return 2;  // CHAN_SEND chReg valReg
                case 0xA7: return 2;  // CHAN_RECV dst chReg
                case 0xA8: return 1;  // CHAN_CLOSE chReg
                case 0xA9: return 0;  // SELECT
                case 0xAA: return 1;  // MULTI_RETURN src
                case 0xAB: return 2;  // LOAD_MULTI_RETURN dst idx
                case 0xAC: return 2;  // STRUCT_NEW dst fieldCount
                case 0xAD: return 3;  // STRUCT_GET dst objReg nameIdx
                case 0xAE: return 3;  // STRUCT_SET objReg nameIdx valReg
                case 0xAF: return 2;  // PTR_ADDR dst srcSlot
                case 0xB0: return 2;  // PTR_DEREF dst srcReg
                case 0xB1: return 3;  // APPEND dst srcArr elemReg
                case 0xB2: return 3;  // SLICE_MAKE dst srcArr lenReg capReg
                case 0xB3: return 4;  // SLICE_EXPR dst srcArr low high
                case 0xB4: return 2;  // STRING_TO_INT dst src
                case 0xB5: return 2;  // STRING_TO_FLOAT dst src
                case 0xB6: return 2;  // INT_TO_STRING dst src
                case 0xB7: return 2;  // FLOAT_TO_STRING dst src
                case 0xB8: return 2;  // INT_TO_FLOAT dst src
                case 0xB9: return 2;  // FLOAT_TO_INT dst src
                case 0xBA: return 2;  // RANGE_PREP dst src
                case 0xBB: return 4;  // RANGE_NEXT dst iterReg jump(2)
                case 0xBC: return 5;  // RANGE_NEXT_KV dstKey dstVal iterReg jump(2)
                case 0xBD: return 3;  // CLOSURE dst fnIdx uvCount [uvRegs...]
                case 0xBE: return 2;  // LOAD_UPVALUE dst uvIdx
                case 0xBF: return 2;  // STORE_UPVALUE uvIdx src
                case 0xC0: return 3;  // CALL_CLOSURE dst closureReg argc
                case 0xC1: return 4;  // INVOKE_VIRTUAL dst receiver method argc
                default: return 0;
            }
        };

        auto opInfo = [](uint8_t op) -> const char* {
            switch (op) {
                case 0x00: return "NOP";
                case 0x10: return "LOAD_CONST";
                case 0x11: return "LOAD_GLOBAL";
                case 0x12: return "STORE_GLOBAL";
                case 0x13: return "LOAD_LOCAL";
                case 0x14: return "STORE_LOCAL";
                case 0x15: return "MOVE";
                case 0x20: return "ADD_INT";
                case 0x21: return "SUB_INT";
                case 0x22: return "MUL_INT";
                case 0x23: return "DIV_INT";
                case 0x24: return "MOD_INT";
                case 0x25: return "NEG_INT";
                case 0x26: return "ADD_FLOAT";
                case 0x27: return "SUB_FLOAT";
                case 0x28: return "MUL_FLOAT";
                case 0x29: return "DIV_FLOAT";
                case 0x2A: return "NEG_FLOAT";
                case 0x30: return "EQ";
                case 0x31: return "NE";
                case 0x32: return "LT";
                case 0x33: return "LE";
                case 0x34: return "GT";
                case 0x35: return "GE";
                case 0x36: return "AND";
                case 0x37: return "OR";
                case 0x38: return "NOT";
                case 0x40: return "JUMP";
                case 0x41: return "JUMP_IF_TRUE";
                case 0x42: return "JUMP_IF_FALSE";
                case 0x43: return "LOOP";
                case 0x50: return "CALL";
                case 0x54: return "CALL_VALUE";
                case 0x51: return "RETURN";
                case 0x52: return "PUSH";
                case 0x53: return "POP";
                case 0x60: return "NEW_OBJECT";
                case 0x61: return "GET_FIELD";
                case 0x62: return "SET_FIELD";
                case 0x63: return "NEW_ARRAY";
                case 0x64: return "GET_ELEM";
                case 0x65: return "SET_ELEM";
                case 0x66: return "LEN";
                case 0x70: return "PRINT";
                case 0x71: return "INPUT";
                case 0x72: return "HALT";
                case 0x80: return "CONCAT";
                case 0x81: return "INDEX";
                case 0x90: return "HAS";
                case 0xA0: return "PANIC";
                case 0xA1: return "RECOVER";
                case 0xA2: return "DEFER_PUSH";
                case 0xA3: return "DEFER_POP";
                case 0xA4: return "GO";
                case 0xA5: return "CHAN_MAKE";
                case 0xA6: return "CHAN_SEND";
                case 0xA7: return "CHAN_RECV";
                case 0xA8: return "CHAN_CLOSE";
                case 0xA9: return "SELECT";
                case 0xAA: return "MULTI_RETURN";
                case 0xAB: return "LOAD_MULTI_RETURN";
                case 0xAC: return "STRUCT_NEW";
                case 0xAD: return "STRUCT_GET";
                case 0xAE: return "STRUCT_SET";
                case 0xAF: return "PTR_ADDR";
                case 0xB0: return "PTR_DEREF";
                case 0xB1: return "APPEND";
                case 0xB2: return "SLICE_MAKE";
                case 0xB3: return "SLICE_EXPR";
                case 0xB4: return "STRING_TO_INT";
                case 0xB5: return "STRING_TO_FLOAT";
                case 0xB6: return "INT_TO_STRING";
                case 0xB7: return "FLOAT_TO_STRING";
                case 0xB8: return "INT_TO_FLOAT";
                case 0xB9: return "FLOAT_TO_INT";
                case 0xBA: return "RANGE_PREP";
                case 0xBB: return "RANGE_NEXT";
                case 0xBC: return "RANGE_NEXT_KV";
                case 0xBD: return "CLOSURE";
                case 0xBE: return "LOAD_UPVALUE";
                case 0xBF: return "STORE_UPVALUE";
                case 0xC0: return "CALL_CLOSURE";
                case 0xC1: return "INVOKE_VIRTUAL";
                default: return "??";
            }
        };

        out << "=== Disassembly ===" << std::endl;
        for (const auto& f : functions) {
            out << "fn " << f.name << " entry=" << (int)f.entry
                << " arity=" << (int)f.arity << " nlocals=" << (int)f.nlocals
                << " upvalues=" << (int)f.upvalueCount << std::endl;
        }
        out << "--- bytecode ---" << std::endl;
        size_t i = 0;
        while (i < bytecode.size()) {
            uint8_t op = bytecode[i];
            int n = opsz(op);
            out << "  " << i << ": " << opInfo(op);
            for (int k = 0; k < n && i + 1 + k < bytecode.size(); ++k) {
                out << " " << (int)bytecode[i + 1 + k];
            }
            if (op == 0xBD && i + 3 < bytecode.size()) {
                uint8_t uvCountByte = bytecode[i + 3];
                for (int k = 0; k < uvCountByte && i + 4 + k < bytecode.size(); ++k) {
                    out << " uv" << k << "=r" << (int)bytecode[i + 4 + k];
                }
                n += uvCountByte; // 包含 upvalue 寄存器
            }
            out << std::endl;
            i += 1 + n;
        }
    }
};

#endif
