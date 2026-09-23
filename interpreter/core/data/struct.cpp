#include "Dictionary.hpp"
#include "../Value.hpp"
#include <unordered_map>
#include <cstring>

using std::string;

struct StructFieldDef {
    KeyType type;
    int offset;
};

struct StructDef {
    size_t size;
    size_t fieldCount;
    std::unordered_map<string, StructFieldDef> fields;
};

static std::unordered_map<string, StructDef> structRegistry;

static KeyType parseKeyType(const char* typeStr) {
    if (strcmp(typeStr, "int") == 0) return KeyType::INT;
    if (strcmp(typeStr, "str") == 0) return KeyType::STR;
    if (strcmp(typeStr, "ptr") == 0) return KeyType::PTR;
    return KeyType::INT;
}

static size_t getKeyTypeSize(KeyType type) {
    switch (type) {
        case KeyType::INT: return sizeof(int);
        case KeyType::STR: return sizeof(const char*);
        case KeyType::PTR: return sizeof(void*);
        default: return sizeof(int);
    }
}

void* structNew(const char** args, int argc) {
    if (argc < 3) return nullptr;
    if (strcmp(args[0], "struct") != 0) return nullptr;

    const char* name = args[1];

    size_t offset = 0;
    std::unordered_map<string, StructFieldDef> fields;

    for (int i = 2; i < argc; i++) {
        const char* fieldDef = args[i];

        char fieldName[64];
        const char* typeStr = nullptr;

        const char* colon = strchr(fieldDef, ':');
        if (!colon) continue;

        int nameLen = colon - fieldDef;
        strncpy(fieldName, fieldDef, nameLen);
        fieldName[nameLen] = '\0';

        typeStr = colon + 1;

        KeyType type = parseKeyType(typeStr);
        size_t typeSize = getKeyTypeSize(type);

        fields[fieldName] = {type, static_cast<int>(offset)};
        offset += typeSize;
    }

    StructDef def;
    def.size = offset;
    def.fieldCount = fields.size();
    def.fields = std::move(fields);
    structRegistry[name] = def;

    return new char[offset];
}

void structDelete(void* data) {
    delete[] static_cast<char*>(data);
}

void* structGetField(void* data, const char* structName, const char* fieldName) {
    auto it = structRegistry.find(structName);
    if (it == structRegistry.end()) return nullptr;

    auto fit = it->second.fields.find(fieldName);
    if (fit == it->second.fields.end()) return nullptr;

    return static_cast<char*>(data) + fit->second.offset;
}

void structSetInt(void* data, const char* structName, const char* fieldName, int val) {
    void* field = structGetField(data, structName, fieldName);
    if (field) *(int*)field = val;
}

int structGetInt(void* data, const char* structName, const char* fieldName) {
    void* field = structGetField(data, structName, fieldName);
    if (!field) return 0;
    return *(int*)field;
}

void structSetPtr(void* data, const char* structName, const char* fieldName, void* val) {
    void* field = structGetField(data, structName, fieldName);
    if (field) *(void**)field = val;
}

void* structGetPtr(void* data, const char* structName, const char* fieldName) {
    void* field = structGetField(data, structName, fieldName);
    if (!field) return nullptr;
    return *(void**)field;
}
