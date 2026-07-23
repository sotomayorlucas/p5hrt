#include "p5hrt/json.hpp"

#include <cmath>
#include <cstdio>

namespace p5hrt {

JsonWriter::JsonWriter(std::ostream &out, bool pretty) : out_(out), pretty_(pretty) {}

void JsonWriter::newline_indent()
{
    if (!pretty_) {
        return;
    }
    out_ << '\n';
    for (size_t i = 0; i < stack_.size(); ++i) {
        out_ << "  ";
    }
}

void JsonWriter::prefix(std::string_view key)
{
    if (stack_.empty()) {
        return;
    }
    Frame &frame = stack_.back();
    if (frame.has_items) {
        out_ << ',';
    }
    frame.has_items = true;
    newline_indent();
    if (frame.is_object) {
        write_escaped(key);
        out_ << (pretty_ ? ": " : ":");
    }
}

void JsonWriter::begin_object(std::string_view key)
{
    prefix(key);
    out_ << '{';
    stack_.push_back({true, false});
}

void JsonWriter::end_object()
{
    const Frame frame = stack_.back();
    stack_.pop_back();
    if (frame.has_items) {
        newline_indent();
    }
    out_ << '}';
}

void JsonWriter::begin_array(std::string_view key)
{
    prefix(key);
    out_ << '[';
    stack_.push_back({false, false});
}

void JsonWriter::end_array()
{
    const Frame frame = stack_.back();
    stack_.pop_back();
    if (frame.has_items) {
        newline_indent();
    }
    out_ << ']';
}

void JsonWriter::write_escaped(std::string_view text)
{
    out_ << '"';
    for (const char raw : text) {
        const auto byte = static_cast<unsigned char>(raw);
        switch (raw) {
        case '"':
            out_ << "\\\"";
            break;
        case '\\':
            out_ << "\\\\";
            break;
        case '\n':
            out_ << "\\n";
            break;
        case '\r':
            out_ << "\\r";
            break;
        case '\t':
            out_ << "\\t";
            break;
        default:
            if (byte < 0x20) {
                // Los bytes >= 0x80 se dejan pasar tal cual: la entrada ya es UTF-8.
                char escape[7];
                std::snprintf(escape, sizeof(escape), "\\u%04x", byte);
                out_ << escape;
            } else {
                out_ << raw;
            }
            break;
        }
    }
    out_ << '"';
}

void JsonWriter::write_integral(int64_t signed_value, bool is_signed, uint64_t unsigned_value)
{
    if (is_signed) {
        out_ << signed_value;
    } else {
        out_ << unsigned_value;
    }
}

void JsonWriter::member(std::string_view key, std::string_view value)
{
    prefix(key);
    write_escaped(value);
}

void JsonWriter::member(std::string_view key, const char *value)
{
    if (value == nullptr) {
        member_null(key);
        return;
    }
    member(key, std::string_view(value));
}

void JsonWriter::member(std::string_view key, bool value)
{
    prefix(key);
    out_ << (value ? "true" : "false");
}

void JsonWriter::member_null(std::string_view key)
{
    prefix(key);
    out_ << "null";
}

void JsonWriter::member_i64(std::string_view key, int64_t value)
{
    prefix(key);
    out_ << value;
}

void JsonWriter::member_u64(std::string_view key, uint64_t value)
{
    prefix(key);
    out_ << value;
}

void JsonWriter::write_double(double value)
{
    if (!std::isfinite(value)) {
        // JSON no admite NaN ni infinito; null es preferible a un documento invalido.
        out_ << "null";
        return;
    }
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.6g", value);
    out_ << buffer;
}

void JsonWriter::member_f64(std::string_view key, double value)
{
    prefix(key);
    write_double(value);
}

void JsonWriter::element(std::string_view value)
{
    prefix({});
    write_escaped(value);
}

void JsonWriter::element(const char *value)
{
    if (value == nullptr) {
        prefix({});
        out_ << "null";
        return;
    }
    element(std::string_view(value));
}

void JsonWriter::element(bool value)
{
    prefix({});
    out_ << (value ? "true" : "false");
}

void JsonWriter::finish()
{
    out_ << '\n';
}

} // namespace p5hrt
