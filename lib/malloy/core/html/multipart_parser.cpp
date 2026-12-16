#include "multipart_parser.hpp"
#include "../utils.hpp"
#include "../http/utils.hpp"

using namespace malloy;
using namespace malloy::html;

std::vector<multipart_parser::part>
multipart_parser::parse(const malloy::http::request<>& req)
{
    // Look for the boundary
    // Note: It's a parameter of the Content-Type header field. It may be quoted and contain '='.
    const auto it = req.find(malloy::http::field::content_type);
    if (it == req.end())
        return { };
    const auto boundary = malloy::http::header_parameter(it->value(), "boundary");
    if (!boundary || boundary->empty())
        return { };

    // Parse
    return parse(req.body(), std::string{ *boundary });
}

std::vector<multipart_parser::part>
multipart_parser::parse(const std::string_view body, const std::string& boundary)
{
    std::vector<part> parts;

    // Sanity check
    if (body.empty() || boundary.empty())
        return { };

    // Prepare boundary lines
    const std::string boundary_line      = "--" + boundary + "\r\n";
    const std::string boundary_line_last = "--" + boundary + "--";

    // Build list of boundary indexes
    std::vector<std::string_view::size_type> boundary_starts;
    std::string_view::size_type boundary_pos = 0;
    while (true) {
        // Look for boundary line
        boundary_pos = body.find(boundary_line, boundary_pos);
        if (boundary_pos == std::string_view::npos || boundary_pos >= body.size())
            break;

        boundary_starts.push_back(boundary_pos);

        // Move on to the next boundary
        boundary_pos += boundary_line.size();
    }
    if (boundary_starts.empty())
        return { };

    // Find the location of the ending boundary line
    const auto& last_boundary_pos = body.find(boundary_line_last, boundary_starts.back());
    if (last_boundary_pos == std::string_view::npos)
        return { };
    boundary_starts.push_back(last_boundary_pos);

    // Split into individual bodies/parts
    std::vector<std::string_view> parts_raw;
    for (std::size_t i = 0; i < boundary_starts.size()-1; ++i) {
        const auto& start_pos = boundary_starts[i + 0] + boundary_line.size();
        const auto& end_pos   = boundary_starts[i + 1];
        const auto& count     = end_pos - start_pos;

        // Extract the part/body
        const std::string_view& part_raw = body.substr(start_pos, count);

        // Parse the part/body
        const auto& part = parse_part(part_raw);
        if (part)
            parts.emplace_back(std::move(part.value()));
    }

    return parts;
}

std::optional<multipart_parser::part>
multipart_parser::parse_part(const std::string_view part_raw)
{
    struct part p;

    // Sanity check
    if (part_raw.empty())
        return { };

    // Line-by-line
    // Note: Only look at the header lines. Don't split the content (which might be a large file).
    std::string_view::size_type char_counter = 0;
    bool found_content = false;
    while (char_counter < part_raw.size()) {
        const auto eol = part_raw.find("\r\n", char_counter);
        if (eol == std::string_view::npos)
            break;
        const std::string_view line = part_raw.substr(char_counter, eol - char_counter);

        // Keep track of how many characters we already processed
        char_counter = eol + 2;

        // Look for empty line before content starts
        if (line.empty()) {
            found_content = true;
            break;
        }

        // Split the header field into name & value
        // Note: Field names are case-insensitive
        const auto colon_pos = line.find(':');
        if (colon_pos == std::string_view::npos)
            continue;
        const std::string_view name = line.substr(0, colon_pos);
        const std::string_view value = malloy::http::detail::trim(line.substr(colon_pos + 1));

        // Get Content-Disposition
        if (boost::beast::iequals(name, str_disposition))
            p.disposition = value;

        // Get Content-Type
        else if (boost::beast::iequals(name, str_type))
            p.type = value;
    }

    // Malformed part
    if (!found_content || char_counter + 2 > part_raw.size())
        return { };

    // Grab the content
    p.content = part_raw.substr(char_counter, part_raw.size()-char_counter-2);  // We do -2 to drop the last \r\n after the value

    return p;
}
