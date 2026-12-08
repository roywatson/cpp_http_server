#include "http/headers.hpp"

#include "ascii.hpp"

#include <algorithm>
#include <utility>

namespace http {

using detail::iequals;

void Headers::add(std::string name, std::string value) {
    fields_.push_back({.name = std::move(name), .value = std::move(value)});
}

void Headers::set(std::string name, std::string value) {
    remove(name);
    add(std::move(name), std::move(value));
}

std::size_t Headers::remove(std::string_view name) {
    return std::erase_if(fields_,
                         [name](const HeaderField& field) { return iequals(field.name, name); });
}

std::optional<std::string_view> Headers::get(std::string_view name) const noexcept {
    const auto it = std::ranges::find_if(
        fields_, [name](const HeaderField& field) { return iequals(field.name, name); });
    if (it == fields_.end()) {
        return std::nullopt;
    }
    return it->value;
}

bool Headers::contains(std::string_view name) const noexcept {
    return get(name).has_value();
}

std::size_t Headers::count(std::string_view name) const noexcept {
    return static_cast<std::size_t>(std::ranges::count_if(
        fields_, [name](const HeaderField& field) { return iequals(field.name, name); }));
}

} // namespace http
