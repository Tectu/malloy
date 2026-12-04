#include "cookie.hpp"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <stdexcept>
#include <string_view>

using namespace malloy::http;

std::string
cookie::to_string() const
{
    // Prevent injecting attributes or header fields
    const auto valid = [](const std::string_view str) {
        return std::ranges::none_of(str, [](const char c) {
            return c == ';' || std::iscntrl(static_cast<unsigned char>(c));
        });
    };
    if (!valid(name) || name.find('=') != std::string::npos || !valid(value) || !valid(expires) || !valid(domain) || !valid(path.string()))
        throw std::invalid_argument("cookie contains invalid characters.");

    std::ostringstream ss;

    ss << name << "=" << value << ";";

    if (!expires.empty())
        ss << "Expires=" << expires << ";";

    if (max_age != std::chrono::seconds::zero())
        ss << "Max-Age=" << max_age.count() << ";";

    if (!domain.empty())
        ss << "Domain=" << domain << ";";

    if (!path.empty())
        ss << "Path=" << path << ";";

    ss << "SameSite=";
    switch (same_site) {
        case same_site_t::strict:   ss << "Strict"; break;
        case same_site_t::lax:      ss << "Lax"; break;
        case same_site_t::none:     ss << "None"; break;
    }
    ss << ";";

    if (secure || same_site == same_site_t::none)
        ss << "Secure;";

    if (http_only)
        ss << "HttpOnly;";

    // ToDo: Ensure that we're not sending a trailing ;

    return ss.str();
}
