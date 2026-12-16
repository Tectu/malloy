#include "form.hpp"
#include "multipart_parser.hpp"
#include "../utils.hpp"
#include "../http/utils.hpp"

#include <algorithm>
#include <sstream>
#include <vector>

using namespace malloy::html;

namespace
{

    /**
     * Decode a name or a value of an urlencoded form.
     *
     * @details Other than in the path of a URL, a '+' stands for a space here.
     *
     * @param str The encoded name or value.
     * @return The decoded name or value.
     */
    [[nodiscard]]
    std::string
    decode_urlencoded(const std::string_view str)
    {
        std::string ret{ str };

        // Note: This needs to happen first, an encoded '+' ("%2B") is a literal one.
        std::ranges::replace(ret, '+', ' ');
        malloy::url_decode(ret);

        return ret;
    }

}

form::form(
    const http::method method,
    std::string action,
    const encoding enc
) :
    m_method(method),
    m_action(std::move(action)),
    m_encoding(enc)
{
}

form_field&
form::field_from_name(const std::string_view field_name)
{
    const auto& it = std::find_if(
        std::begin(m_fields),
        std::end(m_fields),
        [&field_name](const auto& ef) {
            return ef.name == field_name;
        }
    );
    if (it == std::end(m_fields))
        throw std::logic_error("field with specified name does not exists.");

    return *it;
}

const form_field&
form::field_from_name(const std::string_view field_name) const
{
    const auto& it = std::find_if(
        std::begin(m_fields),
        std::end(m_fields),
        [&field_name](const auto& ef) {
            return ef.name == field_name;
        }
    );
    if (it == std::end(m_fields))
        throw std::logic_error("field with specified name does not exists.");

    return *it;
}

// ToDo: This should be handled by malloy's core MIME-type system.
std::string_view
form::encoding_to_string(const enum encoding enc)
{
    using namespace std::literals;

    switch (enc) {
        case encoding::url:         return "application/x-www-form-urlencoded"sv;
        case encoding::multipart:   return "multipart/form-data"sv;
        case encoding::plain:       return "text/plain"sv;
    }

    return { };
}

// ToDo: This should be handled by malloy's core MIME-type system.
std::optional<form::encoding>
form::encoding_from_string(const std::string_view str)
{
    // Only look at the media type: Parameters may follow (eg. a charset or the boundary)
    const std::string_view media_type = http::detail::trim(str.substr(0, str.find(';')));

    // URL
    if (boost::beast::iequals(media_type, "application/x-www-form-urlencoded"))
        return encoding::url;

    // Multipart
    // ToDo: Also check for existing & valid boundary?
    if (boost::beast::iequals(media_type, "multipart/form-data"))
        return encoding::multipart;

    // Plain
    if (boost::beast::iequals(media_type, "text/plain"))
        return encoding::plain;

    return { };
}

bool
form::add_field(form_field&& field)
{
    // Sanity check name
    if (field.name.empty())
        return false;

    // Prevent adding a field with the same name
    if (has_field(field.name))
        return false;

    m_fields.emplace_back(std::move(field));

    return true;
}

bool
form::has_field(const std::string_view field_name) const
{
    const auto& it = std::find_if(
        std::cbegin(m_fields),
        std::cend(m_fields),
        [&field_name](const auto& ef) {
            return ef.name == field_name;
        }
    );

    return it != std::cend(m_fields);
}

void
form::populate(const form_data& data)
{
    for (const auto& ffd : data.fields) {
        // Find the corresponding field
        if (!has_field(ffd.name))
            continue;
        auto& field = field_from_name(ffd.name);

        // Set value
        field.populate(ffd);
    }
}

void
form::clear_values()
{
    for (auto& field : m_fields)
        field.value = { };
}

std::optional<form_data>
form::parse(const malloy::http::request<>& req)
{
    // Look-up Content-Type field
    const std::string_view& content_type = req.base()[malloy::http::field::content_type];
    if (content_type.empty())
        return { };

    // Parse content-type encoding
    const auto enc = encoding_from_string(content_type);
    if (!enc)
        return { };

    // Parse
    switch (*enc) {
        case encoding::url:         return parse_urlencoded(req);
        case encoding::multipart:   return parse_multipart(req);
        case encoding::plain:       return parse_plain(req);
    }

    return { };
}

std::optional<form_data>
form::parse_urlencoded(const malloy::http::request<>& req)
{
    using namespace std::literals;

    // Create the form data
    form_data fd;

    try {
        // Split pairs
        for_each_split(req.body(), "&"sv, [&fd](const std::string_view pair_str) {
            // Split name & value at the first '='. The value may be empty (or missing altogether).
            const auto eq_pos = pair_str.find('=');
            const std::string_view name = pair_str.substr(0, eq_pos);
            const std::string_view value = (eq_pos == std::string_view::npos) ? std::string_view{ } : pair_str.substr(eq_pos + 1);
            if (name.empty())
                return;

            // Create field data
            form_field_data ffd;
            ffd.name = decode_urlencoded(name);
            ffd.content = decode_urlencoded(value);

            // Record
            fd.fields.emplace_back(std::move(ffd));
        });
    }
    catch (const std::exception&) {
        return { };
    }

    return fd;
}

std::optional<form_data>
form::parse_multipart(const malloy::http::request<>& req)
{
    using namespace std::literals;

    // Create the form data
    form_data fd;

    try {
        // Parse
        const auto& parts = multipart_parser::parse(req);
        for (const multipart_parser::part& part : parts) {
            // Decompose disposition
            const std::string_view name = http::header_parameter(part.disposition, "name").value_or(std::string_view{ });
            const std::string_view filename = http::header_parameter(part.disposition, "filename").value_or(std::string_view{ });
            if (name.empty())
                return { };  // According to the 'multipart/form-data' spec the 'name' field is required

            // Create field data
            form_field_data ffd;
            ffd.name = name;
            ffd.dispositions = part.disposition;
            ffd.filename = filename;
            ffd.type = part.type;
            ffd.content = part.content;

            // Record
            fd.fields.emplace_back(std::move(ffd));
        }
    }
    catch (const std::exception&) {
        return { };
    }

    return fd;
}

std::optional<form_data>
form::parse_plain(const malloy::http::request<>& req)
{
    using namespace std::literals;

    // Create the form data
    form_data fd;

    try {
        // Each field is encoded as: {key}={value}\r\n
        for_each_split(req.body(), "\r\n"sv, [&fd](const std::string_view line) {
            // Retrieve key/value
            // Note: Nothing is encoded here: The value may contain '=' itself (or be empty).
            const auto eq_pos = line.find('=');
            if (eq_pos == std::string_view::npos || eq_pos == 0)
                return;
            const std::string_view name = line.substr(0, eq_pos);
            const std::string_view value = line.substr(eq_pos + 1);

            // Create field data
            form_field_data ffd;
            ffd.name = name;
            ffd.content = value;

            // Record
            fd.fields.emplace_back(std::move(ffd));
        });
    }
    catch (const std::exception&) {
        return { };
    }

    return fd;
}
