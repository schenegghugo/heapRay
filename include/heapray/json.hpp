// heapRay: a small JSON reader and writer, for talking to clangd. No dependency.
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace heapray {

class Json {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Json() = default;
    Json(bool b) : type_(Type::Bool), number_(b) {}
    Json(int n) : type_(Type::Number), number_(n) {}
    Json(size_t n) : type_(Type::Number), number_(double(n)) {}
    Json(double n) : type_(Type::Number), number_(n) {}
    Json(const char* s) : type_(Type::String), string_(s) {}
    Json(std::string s) : type_(Type::String), string_(std::move(s)) {}
    static Json array(std::vector<Json> items = {});
    static Json object(std::map<std::string, Json> members = {});

    Type type() const { return type_; }
    bool is_null() const { return type_ == Type::Null; }
    // What it holds, or the given value if it is of another type: an answer from another program
    // may lack anything.
    bool boolean(bool otherwise = false) const { return type_ == Type::Bool ? number_ != 0 : otherwise; }
    double number(double otherwise = 0) const { return type_ == Type::Number ? number_ : otherwise; }
    const std::string& string() const { return string_; }          // "" if it is not one
    const std::vector<Json>& items() const { return items_; }      // none if it is not an array
    const std::map<std::string, Json>& members() const { return members_; }
    const Json& operator[](const std::string& key) const;          // a null one if it is not there
    bool has(const std::string& key) const { return members_.count(key) != 0; }

    std::string write() const;
    // False if `text` is not one JSON value (and nothing after it).
    static bool read(std::string_view text, Json& out);

private:
    Type type_ = Type::Null;
    double number_ = 0;
    std::string string_;
    std::vector<Json> items_;
    std::map<std::string, Json> members_;
};

}  // namespace heapray
