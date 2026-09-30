#ifndef BYTECODE_FILE_HPP
#define BYTECODE_FILE_HPP

#include "../core/Value.hpp"
#include "../core/Object.hpp"
#include <vector>
#include <string>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <functional>
#include <unordered_map>

// 字节码文件格式（5.5）：带源码哈希，命中校验可跳过编译。
// 布局：MAGIC(4) | VERSION(1) | HASH_LEN(2) | HASH(HASH_LEN) | FUNCS(1)
//       | [fn: ENTRY(2) ARITY(1) NLOCALS(1) NAMELEN(1) NAME] | CONST_COUNT(1)
//       | [const: TYPE(1) ...] | BYTECODE_LEN(4) | BYTECODE
//
// VERSION 2：ENTRY 由 1 字节改为 2 字节（见 VMBase::FunctionEntry::entry）。
// 旧的 1 字节版本缓存文件会被判为格式不符而重新编译，不会被误读。
//
// VERSION 3：算术语义改为「int op int -> int，夹带 float 才提升」。
// 指令编码和长度都没变，但编译器改为发射 OP_*_INT 而非 OP_*_FLOAT，
// 所以 VERSION 2 缓存里的算术会在运行期给出不同的值（比如 7/2 得 3 而非
// 3.5）—— 这属于静默的语义偏差，必须靠版本号把旧缓存整个作废，不能复用。
//
// VERSION 4：OP_DEFER_PUSH / OP_CLOSURE 的操作数不兼容（详见 VERSION 常量处）。
// 这一条尤其重要：改的是**操作数**而不是指令编码，改编译器时最容易忘记升版本，
// 而旧缓存被误读的表现是随机崩在堆上，不指向任何具体改动。
class BytecodeFile {
public:
    struct FunctionInfo {
        uint16_t entry;
        uint8_t arity;
        uint8_t nlocals;
        std::string name;
    };

private:
    static const uint8_t MAGIC0 = 'L';
    static const uint8_t MAGIC1 = 'K';
    static const uint8_t MAGIC2 = 'G';
    static const uint8_t MAGIC3 = 'B';
    // VERSION 4：两条指令的**操作数**变了，长度和语义都不兼容旧缓存。
    //
    //   OP_DEFER_PUSH  多了 1 个操作数（实参个数 argc）
    //   OP_CLOSURE     尾部操作数的含义从「寄存器号」变成「外层帧局部槽号」
    //
    // 两条都是**解码即错位/错义**的改动：前者让取指偏移整体错一位，后者长度
    // 相同但会把寄存器号当成槽号去读 call_stack，越界写坏堆。
    // 实测症状是进程退出时 0xC0000374（堆损坏）—— 错义发生在几百万条指令之后
    // 才炸，且只在用到嵌套闭包的程序上出现，非常难归因。
    //
    // 旧缓存的源码哈希不会变（源码没改，编译器改了），所以只能靠版本号作废。
    static const uint8_t VERSION = 4;

    // 简单的 FNV-1a 哈希，用于源码失效校验（5.5）
    static std::string hashSource(const std::string& src) {
        uint64_t h = 1469598103934665603ULL;
        for (unsigned char c : src) {
            h ^= c;
            h *= 1099511628211ULL;
        }
        char buf[17];
        std::snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)h);
        return std::string(buf);
    }

    static void writeU16(std::ostream& os, uint16_t v) {
        os.put((v >> 8) & 0xFF);
        os.put(v & 0xFF);
    }

    static void writeU32(std::ostream& os, uint32_t v) {
        os.put((v >> 24) & 0xFF);
        os.put((v >> 16) & 0xFF);
        os.put((v >> 8) & 0xFF);
        os.put(v & 0xFF);
    }

    static uint16_t readU16(std::istream& is) {
        int hi = is.get();
        int lo = is.get();
        return (static_cast<uint16_t>(hi) << 8) | static_cast<uint16_t>(lo);
    }

    static uint32_t readU32(std::istream& is) {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            v = (v << 8) | static_cast<uint8_t>(is.get());
        }
        return v;
    }

public:
    std::vector<uint8_t> bytecode;
    std::vector<Value> constants;
    std::vector<FunctionInfo> functions;
    std::string source_hash;

    static std::string defaultCachePath(const std::string& source) {
        return ".lgg_cache_" + hashSource(source) + ".bc";
    }

    // 9.5 字节码格式版本（缓存文件头写入，加载时校验，不匹配即视为失效）
    static uint8_t formatVersion() { return VERSION; }

    // 从函数名反推方法分派表（`ClassName::method` -> 函数下标）。
    //
    // 缓存命中时用这个，而不是从缓存里再读一张表 —— 因为**表是可推导的**：
    // 方法在函数表里本来就叫 `Class.method`，这个名字已经存在
    // FunctionInfo::name 里了。类名和方法名都是标识符，都不含 '.'，所以
    // 名字里恰好有一个 '.' 就一定是方法，加个 section 反而多一处会写错的代码。
    //
    // 前提：下标必须和最终 VM 函数表里的下标一致。缓存命中路径按
    // cached.functions 的原序构造 function_table，所以这里用循环下标就对得上。
    static std::unordered_map<std::string, uint8_t> deriveMethodTable(
            const std::vector<FunctionInfo>& fns) {
        std::unordered_map<std::string, uint8_t> t;
        for (size_t i = 0; i < fns.size(); ++i) {
            const std::string& n = fns[i].name;
            size_t dot = n.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 >= n.size()) continue;
            if (n.find('.', dot + 1) != std::string::npos) continue; // 两个点，不是方法
            if (i > 0xFF) continue; // 函数下标是 uint8_t，超了本来也调不到
            t[n.substr(0, dot) + "::" + n.substr(dot + 1)] = static_cast<uint8_t>(i);
        }
        return t;
    }

    bool write(const std::string& filename,
               const std::string& source = "") const {
        std::ofstream ofs(filename, std::ios::binary);
        if (!ofs) return false;

        ofs.put(MAGIC0); ofs.put(MAGIC1); ofs.put(MAGIC2); ofs.put(MAGIC3);
        ofs.put(VERSION);

        std::string hash = source.empty() ? source_hash : hashSource(source);
        writeU16(ofs, static_cast<uint16_t>(hash.size()));
        ofs.write(hash.data(), hash.size());

        ofs.put(static_cast<uint8_t>(functions.size()));
        for (const auto& f : functions) {
            writeU16(ofs, f.entry);          // VERSION 2: 2 字节
            ofs.put(f.arity);
            ofs.put(f.nlocals);
            ofs.put(static_cast<uint8_t>(f.name.size()));
            ofs.write(f.name.data(), f.name.size());
        }

        ofs.put(static_cast<uint8_t>(constants.size()));
        for (const auto& c : constants) {
            ofs.put(static_cast<uint8_t>(c.type));
            switch (c.type) {
                case ValueType::NIL:
                    break;
                case ValueType::BOOL:
                    ofs.put(c.as_bool ? 1 : 0);
                    break;
                case ValueType::INT:
                    writeU32(ofs, static_cast<uint32_t>(c.getInt()));
                    break;
                case ValueType::FLOAT: {
                    uint64_t bits;
                    std::memcpy(&bits, &c.as_float, sizeof(double));
                    writeU32(ofs, (bits >> 32) & 0xFFFFFFFF);
                    writeU32(ofs, bits & 0xFFFFFFFF);
                    break;
                }
                case ValueType::OBJECT: {
                    auto* so = static_cast<StringObject*>(c.as_object);
                    uint8_t len = static_cast<uint8_t>(so ? so->length : 0);
                    ofs.put(len);
                    if (so) ofs.write(so->c_str(), len);
                    break;
                }
                default:
                    break;
            }
        }

        writeU32(ofs, static_cast<uint32_t>(bytecode.size()));
        ofs.write(reinterpret_cast<const char*>(bytecode.data()), bytecode.size());

        return static_cast<bool>(ofs);
    }

    bool read(const std::string& filename) {
        std::ifstream ifs(filename, std::ios::binary);
        if (!ifs) return false;
        return parse(ifs);
    }

    // 10.3 从内存中的字节码字符串解析（用于 --read-eko 直接传入内存数据）
    bool readFromMemory(const std::string& data) {
        std::istringstream iss(data, std::ios::binary);
        return parse(iss);
    }

private:
    bool parse(std::istream& ifs) {
        if (ifs.get() != MAGIC0 || ifs.get() != MAGIC1 ||
            ifs.get() != MAGIC2 || ifs.get() != MAGIC3) return false;
        if (ifs.get() != VERSION) return false;

        uint16_t hashLen = readU16(ifs);
        source_hash.resize(hashLen);
        ifs.read(&source_hash[0], hashLen);
        if (ifs.gcount() != hashLen) return false;

        uint8_t fnCount = static_cast<uint8_t>(ifs.get());
        functions.clear();
        for (uint8_t i = 0; i < fnCount; ++i) {
            FunctionInfo f;
            f.entry = readU16(ifs);          // VERSION 2: 2 字节
            f.arity = static_cast<uint8_t>(ifs.get());
            f.nlocals = static_cast<uint8_t>(ifs.get());
            uint8_t nameLen = static_cast<uint8_t>(ifs.get());
            f.name.resize(nameLen);
            if (nameLen) ifs.read(&f.name[0], nameLen);
            functions.push_back(f);
        }

        uint8_t constCount = static_cast<uint8_t>(ifs.get());
        constants.clear();
        for (uint8_t i = 0; i < constCount; ++i) {
            uint8_t t = static_cast<uint8_t>(ifs.get());
            Value v;
            switch (static_cast<ValueType>(t)) {
                case ValueType::NIL:
                    v = Value::fromNil();
                    break;
                case ValueType::BOOL:
                    v = Value::fromBool(ifs.get() != 0);
                    break;
                case ValueType::INT:
                    v = Value::fromInt(static_cast<int64_t>(readU32(ifs)));
                    break;
                case ValueType::FLOAT: {
                    uint64_t bits = (static_cast<uint64_t>(readU32(ifs)) << 32) |
                                    static_cast<uint64_t>(readU32(ifs));
                    double d;
                    std::memcpy(&d, &bits, sizeof(double));
                    v = Value::fromFloat(d);
                    break;
                }
                case ValueType::OBJECT: {
                    uint8_t len = static_cast<uint8_t>(ifs.get());
                    std::string s(len, '\0');
                    if (len) ifs.read(&s[0], len);
                    v.type = ValueType::OBJECT;
                    v.as_object = StringObject::create(s.c_str());
                    break;
                }
                default:
                    v = Value::fromNil();
                    break;
            }
            constants.push_back(v);
        }

        uint32_t bcLen = readU32(ifs);
        bytecode.resize(bcLen);
        if (bcLen) ifs.read(reinterpret_cast<char*>(bytecode.data()), bcLen);
        if (ifs.gcount() != static_cast<std::streamsize>(bcLen)) return false;

        return true;
    }


public:
    // 源码哈希校验（5.5）：命中且一致才复用缓存
    bool validate(const std::string& source) const {
        return !source_hash.empty() && source_hash == hashSource(source);
    }
};

#endif
