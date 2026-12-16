#pragma once

#include "endpoint_http.hpp"
#include "../../core/http/request.hpp"
#include "../../core/http/utils.hpp"
#include "../../core/type_traits.hpp"
#include "../../core/utils.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace malloy::server
{
    /**
     * @brief Endpoint for file serving
     *
     * @details Serves files at a resource path. The url path after the resource
     *          base is appended to a base path on the filesystem. e.g. /content/img.svg
     *          with a resource path of / and a base path of /var/www/content would
     *          result in the file at /var/www/content/content/img.svg being served.
     */
    class endpoint_http_files :
        public endpoint_http
    {
        using write_func = writer_t<boost::beast::http::file_body, boost::beast::http::string_body>;

    public:
        std::string resource_base;
        std::filesystem::path base_path;
        std::string cache_control;

        write_func writer;

        [[nodiscard]]
        bool
        matches_resource(const req_header_t& head) const override
        {
            // Note: Only entire path segments match. A location "/files" is not responsible for "/filesystem".
            return malloy::http::is_resource_prefix(malloy::http::resource_string(head), resource_base);
        }

        [[nodiscard]]
        std::vector<malloy::http::method>
        methods() const override
        {
            return { malloy::http::method::get, malloy::http::method::head };
        }

        [[nodiscard]]
        bool
        matches(const req_header_t& head) const override
        {
            // Only serve files for GET & HEAD requests
            if (head.method() != malloy::http::method::get && head.method() != malloy::http::method::head)
                return false;

            return matches_resource(head);
        }

        [[nodiscard]]
        awaitable<handle_retr>
        handle(const req_t& gens, const http::connection_t& conn) const override
        {
            co_await std::visit(
                [this, &conn](const auto& gen) {
                    return this->serve(gen, conn);
                },
                gens
            );

            co_return std::nullopt;
        }

    private:
        [[nodiscard]]
        awaitable<void>
        serve(const auto& gen, const http::connection_t& conn) const
        {
            const auto req = co_await gen->template body<boost::beast::http::string_body>();
            if (!req)
                co_return;

            // The path of the file relative to the base path
            // Note: The resource is percent-encoded (eg. "%20" for a space in a file name). The generator checks the
            //       decoded path, so an encoded ".." or hidden file is still refused.
            std::string rel_path{ malloy::http::resource_string(*req).substr(resource_base.size()) };
            malloy::url_decode(rel_path);

            // Create response
            auto resp = malloy::http::generator::file(base_path, rel_path);
            std::visit([this]<typename Resp>(Resp& resp){ resp.set(malloy::http::field::cache_control, cache_control); }, resp);  // Add Cache-Control header

            // Send
            co_await writer(*req, std::move(resp), conn);
        }
    };

}
