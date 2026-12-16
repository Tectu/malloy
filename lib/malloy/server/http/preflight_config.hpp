#pragma once

#include "../../core/http/response.hpp"

#include <span>
#include <string>

namespace malloy::server::http
{

    struct preflight_config
    {
        /// The origin which may access the resource (Access-Control-Allow-Origin).
        std::string origin = "http://127.0.0.1:8080";

        /// The request header fields the client may use, eg. "Content-Type, Authorization" (Access-Control-Allow-Headers).
        /// Not sent if empty: A client is then limited to requests without custom header fields.
        std::string allow_headers;

        /**
         * Setup a response.
         *
         * @warning The lifetime of `this` must exceed the lifetime of the passed parameters.
         *
         * @param resp The response to setup.
         * @param methods List of method strings supported.
         */
        // ToDo: Add template for response body
        void
        setup_response(
            malloy::http::response<>& resp,
            std::span<malloy::http::method> methods
        ) const;
    };

}
