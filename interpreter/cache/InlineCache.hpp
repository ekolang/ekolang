#ifndef EKO_INLINE_CACHE_HPP
#define EKO_INLINE_CACHE_HPP

#include "core/Object.hpp"
#include "core/Value.hpp"
#include <cstdint>
#include <string>
#include <unordered_map>

#include <cstring>

// 内联缓存状态机（用于对象属性访问/调用点的单态加速）
enum class CacheState : uint8_t {
    UNINITIALIZED = 0,
    MONOMORPHIC = 1,
    POLYMORPHIC = 2,
    MEGAMORPHIC = 3
};

// 对象属性访问缓存：以 key 字符串为键，缓存最近一次解析结果
class InlineCache {
public:
    CacheState state = CacheState::UNINITIALIZED;
    std::string cached_key;           // 最近命中的属性名
    Value cached_value = Value::fromNil();

    void reset() {
        state = CacheState::UNINITIALIZED;
        cached_key.clear();
        cached_value = Value::fromNil();
    }

    // 在 map 中查找 key，并据此更新缓存状态
    Value lookup(MapObject* map, const std::string& key) {
        return lookup(map, key.c_str());
    }

    Value lookup(MapObject* map, const char* key) {
        if (state == CacheState::UNINITIALIZED) {
            state = CacheState::MONOMORPHIC;
            cached_key = key;
        } else if (state == CacheState::MONOMORPHIC && cached_key != key) {
            state = CacheState::POLYMORPHIC;
        }
        Value v = map->get(key);
        if (state == CacheState::MONOMORPHIC) {
            cached_value = v;
        }
        return v;
    }

    // 无 map 依赖的刷新入口：调用方已解析出值，直接更新状态与缓存值（用于全局变量缓存）
    void update(const std::string& key, Value v) {
        return update(key.c_str(), v);
    }

    void update(const char* key, Value v) {
        if (state == CacheState::UNINITIALIZED) {
            state = CacheState::MONOMORPHIC;
            cached_key = key;
            cached_value = v;
        } else if (state == CacheState::MONOMORPHIC && cached_key != key) {
            state = CacheState::POLYMORPHIC;
        } else if (state == CacheState::MONOMORPHIC && cached_key == key) {
            cached_value = v;
        }
    }

    bool isHit(const std::string& key) const {
        return isHit(key.c_str());
    }

    bool isHit(const char* key) const {
        return state == CacheState::MONOMORPHIC && cached_key == key;
    }
};

// 调用点缓存：缓存最近一次调用的目标函数
class CallCache {
public:
    CacheState state = CacheState::UNINITIALIZED;
    FunctionObject* cached_func = nullptr;
    uint8_t cached_arity = 0;

    void reset() {
        state = CacheState::UNINITIALIZED;
        cached_func = nullptr;
        cached_arity = 0;
    }

    bool isHit(FunctionObject* func) const {
        return state != CacheState::UNINITIALIZED && cached_func == func;
    }

    void set(FunctionObject* func, uint8_t arity) {
        if (state == CacheState::UNINITIALIZED) {
            state = CacheState::MONOMORPHIC;
        } else if (state == CacheState::MONOMORPHIC && cached_func != func) {
            state = CacheState::POLYMORPHIC;
        }
        cached_func = func;
        cached_arity = arity;
    }
};

// 属性缓存：把「字段名 -> map 偏移」缓存下来，单态时直接走偏移，
// 多态/超态时回退到通用查找。目前服务 MAP 类型的 GET_FIELD/SET_FIELD。
class PropertyCache {
public:
    // get/set 各维护一份独立缓存（写入不改变读路径的命中）
    InlineCache get_cache;
    InlineCache set_cache;

    // 对象「形状」标识：同一 shape 的同类对象拥有相同的字段布局，
    // IC 借此把字段名查找降级为单态命中。这里以对象类型近似 shape。
    static inline void* shapeOf(Object* obj) {
        return reinterpret_cast<void*>(static_cast<uintptr_t>(obj->type));
    }

    // 在 map 中按 key 取值，命中 get_cache 时直接走缓存偏移。
    Value* getProperty(Object* obj, const char* key) {
        if (obj->type != ObjectType::MAP) return nullptr;
        const MapObject* map = static_cast<const MapObject*>(obj);
        // 只读查找：必须用 const 重载 getSlot，避免插入不存在的 key
        // 否则会改变 entry_count，进而影响 len(map) 的结果与 native 不一致
        const Value* found = map->getSlot(key);
        if (found) {
            get_cache.update(key, *found);
            return const_cast<Value*>(found);
        }
        return nullptr;
    }

    // 在 map 中按 key 设值，命中或首次解析后刷新 set_cache。
    bool setProperty(Object* obj, const char* key, Value val) {
        if (obj->type != ObjectType::MAP) return false;
        MapObject* map = static_cast<MapObject*>(obj);
        Value* slot = map->getSlot(key);
        if (!slot) return false;
        *slot = val;
        if (!set_cache.isHit(key)) set_cache.update(key, val);
        return true;
    }

    void reset() {
        get_cache.reset();
        set_cache.reset();
    }

    // 这里曾有 stats(mono, poly, mega)（05 号缺陷报告 #17「接口未使用」）：
    // 它只覆盖本类的 get/set 两份缓存，而运行时的 IC 分散在各 VM 的**私有**
    // 成员里（VM.hpp / VMOptimized.hpp 的 field_cache / global_caches /
    // call_cache），接进 --gc-stats 必须给两个 VM 各加公共访问器 —— 接线成本
    // 大于收益（默认走 VMOptimized，只接一个 VM 还会漏掉主路径）。且状态机
    // 目前永远到不了 MEGAMORPHIC，统计没有区分度。已连同单测里唯一的调用点
    // （unit_test_main.cpp 的 PropertyCache 组）一并删除。
    // 如需性能分析再实现，届时应聚合 global_caches 与 call_cache，不止本类。
};

#endif // EKO_INLINE_CACHE_HPP
