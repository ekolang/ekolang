#ifndef TYPES_HPP
#define TYPES_HPP

#include <cstdint>
#include <cstring>

enum class Type : uint8_t {
    NIL,
    INT,
    FLOAT,
    DOUBLE,
    STR,
    BOOL,
    LIST,
    DICTIONARY,
};
