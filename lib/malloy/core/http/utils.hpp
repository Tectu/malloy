#pragma once

#include "types.hpp"
#include "../utils.hpp"

#include <boost/beast/core/string.hpp>
#include <boost/beast/http/message.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace malloy::http
{

    namespace detail
    {

        /**
         * Remove leading and trailing whitespace (spaces and tabs).
         */
        [[nodiscard]]
        constexpr
        std::string_view
        trim(const std::string_view str) noexcept
        {
            constexpr std::string_view whitespace = " \t";

            const auto begin = str.find_first_not_of(whitespace);
            if (begin == std::string_view::npos)
                return { };

            return str.substr(begin, str.find_last_not_of(whitespace) - begin + 1);
        }

        /**
         * Checks whether Windows opens the file a relative path names, and not another one.
         *
         * @details Windows resolves a number of path forms to a file with another name: A backslash separates segments
         *          too, a colon introduces an alternate data stream (or a drive) and trailing dots and spaces of a
         *          segment are dropped. Whatever was decided based on the path as it is written (an access policy, the
         *          check for hidden files) would not apply to the file which gets opened: "private.txt." and
         *          "private.txt::$DATA" are both the file "private.txt".
         *
         * @param rel_path The relative path, with '/' as separator.
         * @return Whether the path is free of such forms.
         */
        [[nodiscard]]
        constexpr
        bool
        is_plain_windows_path(std::string_view rel_path) noexcept
        {
            if (rel_path.find_first_of("\\:") != std::string_view::npos)
                return false;

            while (!rel_path.empty()) {
                const auto pos = rel_path.find('/');
                const auto segment = rel_path.substr(0, pos);
                rel_path = (pos == std::string_view::npos) ? std::string_view{ } : rel_path.substr(pos + 1);

                if (segment.ends_with('.') || segment.ends_with(' '))
                    return false;
            }

            return true;
        }

    }

    template<bool isReq, typename Fields>
    [[nodiscard]]
    std::string_view
    resource_string(const boost::beast::http::header<isReq, Fields>& header)
    {
        const auto target = header.target();

        const auto pos = target.find_first_of("?#");
        if (pos == std::string::npos)
            return target;
        else
            return target.substr(0, pos);
    }

    /**
     * Get the canonical form of the resource path of a request target.
     *
     * @details The query & fragment are dropped, the path is percent-decoded, empty and "." segments are removed and
     *          ".." segments are resolved. This allows comparing paths which are written differently but refer to the
     *          same resource (eg. "/foo/bar", "//foo/bar" and "/foo/./bar").
     *
     * @param target The request target.
     * @return The canonical resource path.
     */
    [[nodiscard]]
    inline
    std::string
    canonical_resource(std::string_view target)
    {
        // Drop query & fragment
        if (const auto pos = target.find_first_of("?#"); pos != std::string_view::npos)
            target = target.substr(0, pos);

        // Decode
        std::string decoded{ target };
        malloy::url_decode(decoded);

        // Build list of segments
        std::vector<std::string_view> segments;
        std::string_view rest{ decoded };
        while (!rest.empty()) {
            const auto pos = rest.find('/');
            const auto segment = rest.substr(0, pos);
            rest = (pos == std::string_view::npos) ? std::string_view{ } : rest.substr(pos + 1);

            if (segment.empty() || segment == ".")
                continue;

            if (segment == "..") {
                if (!segments.empty())
                    segments.pop_back();
                continue;
            }

            segments.emplace_back(segment);
        }

        // Assemble
        std::string ret;
        for (const auto& segment : segments) {
            ret += '/';
            ret += segment;
        }
        if (ret.empty() || decoded.ends_with('/'))
            ret += '/';

        return ret;
    }

    /**
     * Checks whether a resource is located at or below a resource base.
     *
     * @details A resource base only matches entire path segments: "/foo" is the base of "/foo" and "/foo/bar" but not
     *          of "/foobar".
     *
     * @param resource The resource.
     * @param resource_base The resource base.
     * @return Whether the resource is located at or below the resource base.
     */
    [[nodiscard]]
    constexpr
    bool
    is_resource_prefix(const std::string_view resource, const std::string_view resource_base) noexcept
    {
        if (!resource.starts_with(resource_base))
            return false;

        return
            resource.size() == resource_base.size() ||
            resource_base.ends_with('/') ||
            resource[resource_base.size()] == '/';
    }

    /**
     * Assemble the value of the Host header field.
     *
     * @param host The host name or IP address. An IPv6 address gets enclosed in brackets (if it isn't already).
     * @param port The port. Zero leaves it out (which stands for the default port of the scheme).
     * @return The value of the header field.
     */
    [[nodiscard]]
    inline
    std::string
    host_field(const std::string_view host, const std::uint16_t port)
    {
        std::string ret;

        // IPv6 address
        if (host.find(':') != std::string_view::npos && !host.starts_with('[')) {
            ret += '[';
            ret += host;
            ret += ']';
        }
        else
            ret += host;

        if (port != 0) {
            ret += ':';
            ret += std::to_string(port);
        }

        return ret;
    }

    template<bool isReq, typename Fields>
    void
    chop_resource(boost::beast::http::header<isReq, Fields>& head, std::string_view resource)
    {
        head.target(head.target().substr(resource.size()));
    }

    template<bool isReq, typename Fields>
    [[nodiscard]]
    bool
    has_field(const boost::beast::http::header<isReq, Fields>& head, const malloy::http::field check)
    {
        return head.find(check) != head.end();
    }

    /**
     * Split a header value into its individual parts.
     *
     * Example:
     *   input:  "multipart/form-data; boundary=----WebKitFormBoundarynBjZTMv9eqwyCWhj"
     *   output:
     *     - "multipart/form-data"
     *     - "boundary=----WebKitFormBoundarynBjZTMv9eqwyCWhj"
     *
     * @param field_value The value to split.
     * @return The split values
     *
     * @sa malloy::split(std::string_view, std::string_view)
     */
    [[nodiscard]]
    inline
    std::vector<std::string_view>
    split_header_value(std::string_view field_value)
    {
        using namespace std::string_view_literals;

        return malloy::split(field_value, "; "sv);
    }

    /**
     * Get a parameter of a header field value.
     *
     * Example: The parameter "boundary" of `multipart/form-data; boundary="abc"` is `abc`.
     *
     * @details The parameters are what follows the first ';'. The name of a parameter is matched case-insensitively,
     *          whitespace around names and values is ignored and a quoted value is returned without its quotes (but
     *          otherwise as is, escape sequences are not resolved).
     *
     * @param field_value The header field value.
     * @param name The name of the parameter.
     * @return The value of the parameter (if any). This refers to `field_value`.
     */
    [[nodiscard]]
    inline
    std::optional<std::string_view>
    header_parameter(const std::string_view field_value, const std::string_view name)
    {
        auto pos = field_value.find(';');
        while (pos != std::string_view::npos) {
            // The parameter ends at the next ';' which is not part of a quoted value
            const auto begin = pos + 1;
            auto end = begin;
            bool quoted = false;
            for (; end < field_value.size(); ++end) {
                const char c = field_value[end];

                if (quoted && c == '\\')
                    ++end;      // Skip the escaped character
                else if (c == '"')
                    quoted = !quoted;
                else if (c == ';' && !quoted)
                    break;
            }
            const std::string_view parameter = field_value.substr(begin, end - begin);
            pos = (end < field_value.size()) ? end : std::string_view::npos;

            // Split name & value
            const auto eq_pos = parameter.find('=');
            if (eq_pos == std::string_view::npos)
                continue;
            if (!boost::beast::iequals(detail::trim(parameter.substr(0, eq_pos)), name))
                continue;

            std::string_view value = detail::trim(parameter.substr(eq_pos + 1));
            if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
                value = value.substr(1, value.size() - 2);

            return value;
        }

        return std::nullopt;
    }

    /**
     * Parses the value of a Cookie header field.
     *
     * Example:
     *   input:  "foo=bar; session=abc=="
     *   output:
     *     - { "foo", "bar" }
     *     - { "session", "abc==" }
     *
     * @note Pairs without a name or without a '=' are ignored.
     *
     * @param field_value The value of the Cookie header field.
     * @return The cookies as name/value pairs (in order of appearance).
     */
    [[nodiscard]]
    inline
    std::vector<std::pair<std::string_view, std::string_view>>
    parse_cookies(std::string_view field_value)
    {
        using detail::trim;

        std::vector<std::pair<std::string_view, std::string_view>> ret;
        while (!field_value.empty()) {
            // Next pair
            const auto sep_pos = field_value.find(';');
            const auto pair = field_value.substr(0, sep_pos);
            field_value = (sep_pos == std::string_view::npos) ? std::string_view{ } : field_value.substr(sep_pos + 1);

            // Split name & value. The value itself may contain '=' (eg. base64)
            const auto eq_pos = pair.find('=');
            if (eq_pos == std::string_view::npos)
                continue;

            const auto name = trim(pair.substr(0, eq_pos));
            if (name.empty())
                continue;

            ret.emplace_back(name, trim(pair.substr(eq_pos + 1)));
        }

        return ret;
    }

    /**
     * Extracts a cookie value (if any).
     *
     * @tparam isReq
     * @tparam Fields
     * @param header The HTTP header.
     * @param cookie_name The cookie name.
     * @return The cookie value (if any).
     */
    template<bool isReq, typename Fields>
    [[nodiscard]]
    std::optional<std::string_view>
    cookie_value(const boost::beast::http::header<isReq, Fields>& header, const std::string_view cookie_name)
    {
        const auto& [begin, end] = header.equal_range(field::cookie);
        for (auto it = begin; it != end; ++it) {
            for (const auto& [name, value] : parse_cookies(it->value())) {
                if (name == cookie_name)
                    return value;
            }
        }

        return std::nullopt;
    }

}
