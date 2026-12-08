#include "http/version.hpp"

namespace http {

std::string_view version() noexcept {
    return HTTP_VERSION_STRING;
}

} // namespace http
