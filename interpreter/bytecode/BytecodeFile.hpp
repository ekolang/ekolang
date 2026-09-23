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

// 字节码文件格式（5.5）：带源码哈希，命中校验可跳过编译。
// 布局：MAGIC(4) | VERSION(1) | HASH_LEN(2) | HASH(HASH_LEN) | FUNCS(1)
//       | [fn: ENTRY(1) ARITY(1) NLOCALS(1) NAMELEN(1) NAME] | CONST_COUNT(1)
//       | [const: TYPE(1) ...] | BYTECODE_LEN(4) | BYTECODE
class BytecodeFile {
public:
    struct FunctionInfo {
        uint8_t entry;
        uint8_t arity;
        uint8_t nlocals;
        std::string name;
    };

private:
    static const uint8_t MAGIC0 = 'L';
    static const uint8_t MAGIC1 = 'K';
    static const uint8_t MAGIC2 = 'G';
    static const uint8_t MAGIC3 = 'B';
    static const uint8_t VERSION = 1;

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
            ofs.put(f.entry);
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
            f.entry = static_cast<uint8_t>(ifs.get());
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
