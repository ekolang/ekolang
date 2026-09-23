#ifndef DICTIONARY_HPP
#define DICTIONARY_HPP

#include <string>
#include <vector>
#include <unordered_map>
#include <functional>

enum class KeyType {
    INT,
    STR,
    PTR,
};

struct Dict {
    struct Entity {
        std::string key;
        KeyType type;
        union {
            int intVal;
            const char* strVal;
            void* ptrVal;
        };

        Entity() : type(KeyType::INT), intVal(0) {}

        void setInt(int v) {
            type = KeyType::INT;
            intVal = v;
        }

        void setStr(const char* v) {
            type = KeyType::STR;
            strVal = v;
        }

        void setPtr(void* v) {
            type = KeyType::PTR;
            ptrVal = v;
        }

        int getInt() const { return intVal; }
        const char* getStr() const { return strVal; }
        void* getPtr() const { return ptrVal; }
    };

    std::unordered_map<std::string, Entity> data;

    void set(const std::string& key, int val) {
        data[key].key = key;
        data[key].setInt(val);
    }

    void set(const std::string& key, const char* val) {
        data[key].key = key;
        data[key].setStr(val);
    }

    void set(const std::string& key, void* val) {
        data[key].key = key;
        data[key].setPtr(val);
    }

    Entity* get(const std::string& key) {
        auto it = data.find(key);
        if (it != data.end()) return &it->second;
        return nullptr;
    }

    bool has(const std::string& key) const {
        return data.find(key) != data.end();
    }

    void erase(const std::string& key) {
        data.erase(key);
    }

    void clear() {
        data.clear();
    }

    size_t size() const {
        return data.size();
    }
};

#endif
