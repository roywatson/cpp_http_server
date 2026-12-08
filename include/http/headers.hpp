#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace http {

struct HeaderField {
    std::string name;
    std::string value;

    friend bool operator==(const HeaderField&, const HeaderField&) = default;
};

/// An ordered list of header fields. Names are matched case-insensitively.
///
/// Fields stay in the order they were received, including duplicates. A
/// vector beats a map here: a request typically has only a handful of
/// headers, and the order is sometimes meaningful.
class Headers {
public:
    using const_iterator = std::vector<HeaderField>::const_iterator;

    /// Appends a field, keeping any existing fields with the same name.
    void add(std::string name, std::string value);

    /// Replaces all fields named `name` with a single field.
    void set(std::string name, std::string value);

    /// Removes all fields named `name` and returns how many were removed.
    std::size_t remove(std::string_view name);

    /// The value of the first field named `name`, if any.
    [[nodiscard]] std::optional<std::string_view> get(std::string_view name) const noexcept;

    [[nodiscard]] bool contains(std::string_view name) const noexcept;

    /// How many fields are named `name`.
    [[nodiscard]] std::size_t count(std::string_view name) const noexcept;

    [[nodiscard]] std::size_t size() const noexcept { return fields_.size(); }

    [[nodiscard]] bool empty() const noexcept { return fields_.empty(); }

    [[nodiscard]] const_iterator begin() const noexcept { return fields_.begin(); }

    [[nodiscard]] const_iterator end() const noexcept { return fields_.end(); }

    /// Exact comparison: same fields, same order, same case.
    friend bool operator==(const Headers&, const Headers&) = default;

private:
    std::vector<HeaderField> fields_;
};

} // namespace http
