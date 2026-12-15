#pragma once

#include <string>
#include <vector>

namespace json {

// A parsed JSON value. Objects keep their key order.
struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0.0;
    std::string string;
    std::vector<Value> items;      // array elements, or object values
    std::vector<std::string> keys; // object keys, same order as items

    const Value* find(const std::string& key) const;
    std::string text(const std::string& key, const std::string& fallback = {}) const;
    std::vector<std::string> list(const std::string& key) const;
};

bool parse(const std::string& text, Value& out, std::string& error);

} // namespace json
