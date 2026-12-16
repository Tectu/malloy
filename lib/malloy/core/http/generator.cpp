#include "generator.hpp"
#include "response.hpp"
#include "request.hpp"
#include <boost/beast/core/file_base.hpp>

#include <algorithm>
#include <system_error>

using namespace malloy::http;

response<>
generator::ok()
{
    response resp { status::ok };

    return resp;
}

response<>
generator::redirect(const status code, const std::string_view location)
{
    response resp;
    resp.set_status(code);
    resp.set(field::location, location);

    return resp;
}

response<>
generator::bad_request(std::string_view reason)
{
    response res(status::bad_request);
    res.set(field::content_type, "text/plain; charset=utf-8");
    res.body() = reason;

    return res;
}

response<>
generator::not_found(std::string_view resource)
{
    response res(status::not_found);
    res.set(field::content_type, "text/plain; charset=utf-8");
    res.body() = "The resource '" + std::string(resource) + "' was not found.";

    return res;
}

response<>
generator::method_not_allowed(const std::span<const method> allowed)
{
    std::string methods;
    for (const auto m : allowed) {
        if (!methods.empty())
            methods += ", ";
        methods += boost::beast::http::to_string(m);
    }

    response res(status::method_not_allowed);
    res.set(field::content_type, "text/plain; charset=utf-8");
    res.set(field::allow, methods);
    res.body() = "The method is not allowed for this resource.";

    return res;
}

response<>
generator::server_error(std::string_view what)
{
    response res(status::internal_server_error);
    res.set(field::content_type, "text/plain; charset=utf-8");
    res.body() = "An error occurred: '" + std::string(what) + "'";

    return res;
}

generator::file_response
generator::file(const std::filesystem::path& storage_base_path, std::string_view rel_path)
{
    // Sanitize rel_path
    {
        // The file system functions take the path as C string: They would look at another path than the one we check
        if (rel_path.find('\0') != std::string_view::npos)
            return bad_request("resource path must not contain NUL bytes");

        // Drop leading slash, if any
        if (rel_path.starts_with("/"))
            rel_path = rel_path.substr(1);
    }

    // Only append the relative portion as appending an absolute path (eg. "//etc/passwd" or "C:/foo")
    // would replace the storage base path entirely.
    const std::filesystem::path& path = storage_base_path / std::filesystem::path{ rel_path }.relative_path();

    for (const auto& segment : std::filesystem::path{ rel_path }) {
        const auto str = segment.u8string();    // native() is a wstring on Windows

        // Check for relative paths
        // Note: Only entire segments. A name may contain ".." (eg. "a..b.txt").
        if (str == u8"..")
            return bad_request("resource path must not contain \"..\"");

        // Don't serve hidden files & directories (eg. ".git" or ".env"). The only exception is ".well-known" (RFC 8615).
        if (str.starts_with(u8'.') && str != u8".well-known")
            return not_found(rel_path);
    }

    // Windows would open another file than the one the path names (and which the checks above looked at)
    constexpr bool windows_paths = (std::filesystem::path::preferred_separator == '\\');
    if (windows_paths && !detail::is_plain_windows_path(rel_path))
        return not_found(rel_path);

    // Check whether this is a valid file path
    // Note: A path whose status can't be determined (eg. a name which is too long) is not a file we can serve either.
    std::error_code ec_status;
    if (!std::filesystem::is_regular_file(path, ec_status))
        return not_found(rel_path);

    // Make sure that the file is actually located inside the storage base path (it might be a symlink pointing elsewhere)
    {
        std::error_code ec_base, ec_path;
        const auto base_canonical = std::filesystem::canonical(storage_base_path, ec_base);
        const auto path_canonical = std::filesystem::canonical(path, ec_path);
        if (ec_base || ec_path)
            return not_found(rel_path);

        const auto [base_it, path_it] = std::ranges::mismatch(base_canonical, path_canonical);
        if (base_it != std::end(base_canonical))
            return not_found(rel_path);
    }

    // Get mime type
    const std::string_view& mime_type = malloy::mime_type(path);

    // Create response
    response<boost::beast::http::file_body> resp{status::ok};
    resp.set(field::content_type, mime_type);

    boost::beast::error_code ec;
    resp.body().open(path.string().c_str(), boost::beast::file_mode::scan, ec);
    if (ec)
        return server_error(ec.message());

    return resp;
}
