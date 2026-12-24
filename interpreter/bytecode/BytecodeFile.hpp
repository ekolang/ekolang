#ifndef BYTECODE_FILE_HPP
#define BYTECODE_FILE_HPP

#include "../core/Value.hpp"
#include "../core/Object.hpp"
#include "LineRun.hpp"
#include <vector>
#include <string>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <functional>
#include <unordered_map>
#include <cstdlib>   // std::getenv（EKO_CACHE_DIR 缓存目录重定向）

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
//
// VERSION 7：**函数表下标**从单字节扩展为双字节。携带函数下标的 5 条指令
// 操作数宽度 +1：
//   OP_CALL        dst fnIdx(2) argc
//   OP_DEFER_PUSH  fnIdx(2) argc
//   OP_GO          fnIdx(2) argc
//   OP_CLOSURE     dst fnIdx(2) uvCount [uvSlot...]
//   OP_TASK_SPAWN  dst fnIdx(2) argc（当前无 emit 点）
// OP_METHOD_CALL 不在此列 —— 它的函数下标来自 method_table（见
// deriveMethodTable），操作数里只有方法名的常量下标，VERSION 6 已改过。
//
// 与 VERSION 6 同源、常量池那条是姊妹改动：常量下标和函数下标是两个独立的
// 索引空间，但都受「单字节操作数 = 最多 256 项」这个上限约束。
//
// 为什么必须作废旧缓存（而不是就地兼容）：**解码即错位**。OP_CALL 少读一个
// 字节之后，argc 读到的其实是下标高字节，指令指针停在操作数中间 —— 后面每一
// 条指令的边界都错，症状是随机崩在任意一条指令上，不指向任何具体改动。
// 实测形态与 VERSION 4 那条（堆损坏 0xC0000374）是同一类。
//
// 顺带说明 arity / nlocals **没有**跟着拓宽：它们是单函数自身的规模，
// 而局部槽号在字节码里本来就是单字节（OP_LOAD_LOCAL / OP_STORE_LOCAL /
// OP_CLOSURE 的 uv 列表），单函数的天花板是 255 个局部槽，不是 255 个形参。
// 详见 VMBase::FunctionEntry::arity 的注释。
//
// VERSION 5：常量池与函数表的若干字段位宽不足，缓存往返会**静默改变程序语义**。
// 本条不是「改了语义」，是「之前的写法根本没存下完整的信息」，实测证据：
//
//   INT 常量      原来 writeU32 / readU32 —— int64 被截成 32 位。
//                 同一个 .eko 第一次运行得 5000000000，命中缓存后得 705032704
//                 （= 5000000000 mod 2^32）。缓存默认开启，所以任何跑第二遍
//                 的用例都可能悄悄变错。
//   字符串常量     原来长度字段是 uint8_t —— 长度 283 的字面量读回来变 27，
//                 320 变 64，实测恰好是 mod 256；下标越界后甚至取到 nil。
//   三个计数       functions.size() / constants.size() / name.size() 原来都
//                 写成 uint8_t。实测 260 个函数的程序，文件里 FUNCS 写成 26，
//                 独立解析器读出 consumed=1127 / filesize=9977 —— 文件自相矛盾。
//
// 为什么必须升版本而不是就地兼容：旧缓存里那些常量**已经是被截断的值**，
// 位宽补不回来。读到旧文件只能得到错的值，所以整批作废。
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
    //
    // VERSION 5：字段位宽修正。详见文件头 VERSION 5 段落——这一条必须作废旧缓存，
    // 因为旧缓存里的 int64 常量**存的时候就只剩低 32 位**，位宽补不回来。
    //
    // VERSION 6：常量池下标从单字节扩展为双字节。所有含常量下标的指令操作数
    // 宽度 +1（LOAD_CONST / LOAD_GLOBAL / STORE_GLOBAL / GET_FIELD / SET_FIELD /
    // MAKE_TYPE / METHOD_CALL / STRUCT_GET / STRUCT_SET / NATIVE1 / NATIVE2），
    // STRUCT_NEW 的每个字段名从 1 字节变 2 字节。旧缓存的字节码是按 1 字节
    // 常量下标编码的，与新编译器不兼容，必须作废旧缓存。
    //
    // VERSION 7：函数表下标同样从单字节扩展为双字节（OP_CALL / OP_DEFER_PUSH /
    // OP_GO / OP_CLOSURE / OP_TASK_SPAWN 的 fnIdx 操作数 +1 字节）。
    // 与 VERSION 6 一样是「解码即错位」，旧缓存必须整个作废。
    // 详见文件头 VERSION 7 段落。
    static const uint8_t VERSION = 18;

    // VERSION 5：字符串常量长度的合理上限（字节）。
    // 只用于**读**侧挡掉损坏/截断的文件，不限制真实程序 —— 64MB 的字面量
    // 在这个语言里没有任何实际用途，但足以让「长度字段被垃圾数据填满」
    // 的情况立刻判失败，而不是先分配 4GB 再 OOM。
    static const uint32_t MAX_STRING_LEN = 64u * 1024u * 1024u;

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

    // VERSION 5 新增：int64 常量必须按 64 位存。
    // 原来用 writeU32 存 int64，等于**写的时候就把高 32 位丢了**，
    // 读侧无论怎么改都补不回来 —— 所以只能升版本作废旧缓存。
    static void writeU64(std::ostream& os, uint64_t v) {
        for (int i = 7; i >= 0; --i) {
            os.put(static_cast<uint8_t>((v >> (i * 8)) & 0xFF));
        }
    }

    static uint64_t readU64(std::istream& is) {
        uint64_t v = 0;
        for (int i = 0; i < 8; ++i) {
            v = (v << 8) | static_cast<uint8_t>(is.get());
        }
        return v;
    }

public:
    std::vector<uint8_t> bytecode;
    std::vector<Value> constants;
    std::vector<FunctionInfo> functions;
    std::string source_hash;
    // 运行期行号表：(start_pc, line, column)，按 start_pc 升序。pc 落在
    // [start_pc, 下一条) 的指令都算这一位置。只记「位置发生变化」的点。
    std::vector<LineRun> line_runs;

    // 缓存文件默认路径（5.5）：`.lgg_cache_<源码哈希>.bc`。
    //
    // 默认写在**当前工作目录**（历史行为，保持不变）。可用环境变量
    // EKO_CACHE_DIR 把缓存重定向到别的目录，避免污染工作区、或让多个
    // 项目共享同一份缓存：
    //
    //   cmd         : set EKO_CACHE_DIR=D:\ekolang-cache
    //   PowerShell  : $env:EKO_CACHE_DIR = "D:\ekolang-cache"
    //   bash        : export EKO_CACHE_DIR=...
    //
    // 设置后缓存写到 <EKO_CACHE_DIR>/.lgg_cache_<hash>.bc。
    //
    // 规则：
    //   - 未设置或值为空串：回退到当前目录，与旧版本行为完全一致（向后兼容）；
    //   - 值尾部多余的 '/' '\\' 会被去掉，避免拼出 `dir//file`；
    //   - 这里**不创建也不检查目录**：目录不存在时 ofstream/ifstream 打开失败，
    //     上层（Interpreter）把写失败当静默跳过、读失败当缓存未命中，程序照常
    //     重新编译，不影响正确性；
    //   - 拼接统一用 '/'：Windows 的文件 API 同样接受 '/'，不需要按平台切换。
    static std::string defaultCachePath(const std::string& source) {
        const char* dir = std::getenv("EKO_CACHE_DIR");
        std::string filename = ".lgg_cache_" + hashSource(source) + ".bc";
        if (dir && *dir) {
            std::string d(dir);
            while (d.size() > 1 && (d.back() == '/' || d.back() == '\\')) d.pop_back();
            return d + "/" + filename;
        }
        return filename;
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
    //
    // 值类型 uint16_t：函数表下标在字节码里是双字节操作数（见 VERSION 7）。
    // 这里如果仍用 uint8_t，缓存命中路径下第 256 个方法会被登记成下标 0 ——
    // 而这条路径**不经过字节码**，所以不会有取指错位来暴露它，只会在运行期
    // 「调到别的函数上」且无任何报错。
    static std::unordered_map<std::string, uint16_t> deriveMethodTable(
            const std::vector<FunctionInfo>& fns) {
        std::unordered_map<std::string, uint16_t> t;
        for (size_t i = 0; i < fns.size(); ++i) {
            const std::string& n = fns[i].name;
            size_t dot = n.find('.');
            if (dot == std::string::npos || dot == 0 || dot + 1 >= n.size()) continue;
            if (n.find('.', dot + 1) != std::string::npos) continue; // 两个点，不是方法
            if (i > 0xFFFF) continue; // 函数下标是 uint16_t，超了本来也调不到
            t[n.substr(0, dot) + "::" + n.substr(dot + 1)] = static_cast<uint16_t>(i);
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

        writeU32(ofs, static_cast<uint32_t>(functions.size()));   // VERSION 5: 原为 1 字节
        for (const auto& f : functions) {
            writeU16(ofs, f.entry);          // VERSION 2: 2 字节
            ofs.put(f.arity);
            ofs.put(f.nlocals);
            writeU32(ofs, static_cast<uint32_t>(f.name.size()));   // VERSION 5: 原为 1 字节
            ofs.write(f.name.data(), f.name.size());
        }

        writeU32(ofs, static_cast<uint32_t>(constants.size()));   // VERSION 5: 原为 1 字节
        for (const auto& c : constants) {
            ofs.put(static_cast<uint8_t>(c.type));
            switch (c.type) {
                case ValueType::NIL:
                    break;
                case ValueType::BOOL:
                    ofs.put(c.as_bool ? 1 : 0);
                    break;
                case ValueType::INT:
                    // VERSION 5: 原为 writeU32(static_cast<uint32_t>(...))，
                    // int64 被截成低 32 位（5000000000 -> 705032704）。
                    writeU64(ofs, static_cast<uint64_t>(c.getInt()));
                    break;
                case ValueType::FLOAT: {
                    uint64_t bits;
                    std::memcpy(&bits, &c.as_float, sizeof(double));
                    writeU32(ofs, (bits >> 32) & 0xFFFFFFFF);
                    writeU32(ofs, bits & 0xFFFFFFFF);
                    break;
                }
                case ValueType::STRING: {
                    auto* so = static_cast<StringObject*>(c.as_object);
                    // VERSION 5: 原为 uint8_t 长度 —— StringObject::length 是
                    // uint32_t，长度 283 的字面量读回来只剩 27（= 283 mod 256）。
                    // 字符串被从中间切断，多字节 UTF-8 还会被劈在字符边界上。
                    uint32_t len = static_cast<uint32_t>(so ? so->length : 0);
                    writeU32(ofs, len);
                    if (so && len) ofs.write(so->c_str(), len);
                    break;
                }
                case ValueType::OBJECT: {
                    // 向后兼容：处理可能存在的旧 OBJECT 类型字符串
                    auto* so = static_cast<StringObject*>(c.as_object);
                    uint32_t len = static_cast<uint32_t>(so ? so->length : 0);
                    writeU32(ofs, len);
                    if (so && len) ofs.write(so->c_str(), len);
                    break;
                }
                default:
                    break;
            }
        }

        writeU32(ofs, static_cast<uint32_t>(bytecode.size()));
        ofs.write(reinterpret_cast<const char*>(bytecode.data()), bytecode.size());

        // VERSION 13：运行期行号表（pc / line / column）
        writeU32(ofs, static_cast<uint32_t>(line_runs.size()));
        for (const auto& r : line_runs) {
            writeU32(ofs, r.pc);
            writeU32(ofs, r.line);
            writeU32(ofs, r.column);
        }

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

        uint32_t fnCount = readU32(ifs);          // VERSION 5: 原为 uint8_t
        functions.clear();
        for (uint32_t i = 0; i < fnCount; ++i) {
            FunctionInfo f;
            f.entry = readU16(ifs);          // VERSION 2: 2 字节
            f.arity = static_cast<uint8_t>(ifs.get());
            f.nlocals = static_cast<uint8_t>(ifs.get());
            uint32_t nameLen = readU32(ifs); // VERSION 5: 原为 uint8_t
            f.name.resize(nameLen);
            if (nameLen) ifs.read(&f.name[0], nameLen);
            functions.push_back(f);
        }

        uint32_t constCount = readU32(ifs);       // VERSION 5: 原为 uint8_t
        constants.clear();
        for (uint32_t i = 0; i < constCount; ++i) {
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
                    // VERSION 5: 原为 readU32 后 zero-extend，负数与 >2^32 全丢。
                    v = Value::fromInt(static_cast<int64_t>(readU64(ifs)));
                    break;
                case ValueType::FLOAT: {
                    uint64_t bits = (static_cast<uint64_t>(readU32(ifs)) << 32) |
                                    static_cast<uint64_t>(readU32(ifs));
                    double d;
                    std::memcpy(&d, &bits, sizeof(double));
                    v = Value::fromFloat(d);
                    break;
                }
                case ValueType::STRING: {
                    uint32_t len = readU32(ifs);       // VERSION 5: 原为 uint8_t
                    // 位宽从 1 字节放宽到 4 字节，就必须自己兜住「文件被截断 /
                    // 被损坏」这一侧：以前 len 最大 255，std::string s(len,'\0')
                    // 最多分配 255 字节；现在 len 可达 4G，不设闸会直接
                    // bad_alloc 把进程带走。这里对明显不合理的值直接判失败。
                    if (len > MAX_STRING_LEN) return false;
                    std::string s(len, '\0');
                    if (len) ifs.read(&s[0], len);
                    if (ifs.gcount() != static_cast<std::streamsize>(len)) return false;
                    v.type = ValueType::STRING;
                    // 从缓存读回的字符串常量：暂用非 GC 版本创建。
                    // 调用者（Interpreter）在加载常量后会通过 vm->addConstant()
                    // 自动调用 adoptOnce 注册到 GC。
                    v.as_object = StringObject::create(s.c_str());
                    break;
                }
                case ValueType::OBJECT: {
                    // 向后兼容：处理可能存在的旧文件格式
                    uint32_t len = readU32(ifs);
                    if (len > MAX_STRING_LEN) return false;
                    std::string s(len, '\0');
                    if (len) ifs.read(&s[0], len);
                    if (ifs.gcount() != static_cast<std::streamsize>(len)) return false;
                    v.type = ValueType::STRING;
                    // 同上：旧格式字符串常量，调用者会通过 addConstant 注册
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

        // VERSION 13：运行期行号表
        uint32_t runCount = readU32(ifs);
        if (runCount > 10u * 1000u * 1000u) return false;  // 损坏文件兜底
        line_runs.clear();
        line_runs.reserve(runCount);
        for (uint32_t i = 0; i < runCount; ++i) {
            LineRun r;
            r.pc = readU32(ifs);
            r.line = readU32(ifs);
            r.column = readU32(ifs);
            line_runs.push_back(r);
        }

        return true;
    }


public:
    // 源码哈希校验（5.5）：命中且一致才复用缓存
    bool validate(const std::string& source) const {
        return !source_hash.empty() && source_hash == hashSource(source);
    }
};

#endif
