#include "form_renderer.hpp"
#include "form.hpp"

#include <sstream>
#include <string_view>

using namespace malloy::html;

namespace
{
    /**
     * Escape a string for use in HTML content & attribute values.
     */
    [[nodiscard]]
    std::string
    escape(const std::string_view str)
    {
        std::string ret;
        ret.reserve(str.size());

        for (const char c : str) {
            switch (c) {
                case '&':   ret += "&amp;";     break;
                case '<':   ret += "&lt;";      break;
                case '>':   ret += "&gt;";      break;
                case '"':   ret += "&quot;";    break;
                case '\'':  ret += "&#39;";     break;
                default:    ret += c;           break;
            }
        }

        return ret;
    }
}

std::string
form_renderer_basic::render(const form& f) const
{
    std::stringstream ss;

    ss << "<form method=\"" << boost::beast::http::to_string(f.method()) << "\" action=\"" << escape(f.action()) << "\" enctype=\"" << f.encoding_to_string() << "\">\n";
    for (const form_field& field : f.fields()) {
        if (field.type == "submit") {
            ss << "  <button type=\"submit\">" + escape(field.name) + "</button>";
        }

        else {
            if (!field.label.empty())
                ss << "  <label for=\"" << escape(field.html_id()) << "\">" << escape(field.label) << "</label>\n";
            ss << "  <input id=\"" << escape(field.html_id()) << "\" type=\"" << escape(field.type) << "\" name=\"" + escape(field.name) + "\" placeholder=\"" << escape(field.placeholder) << "\" value=\"" << escape(field.value) << "\"/>\n";
        }
    }
    ss << "</form>";

    return ss.str();
}
