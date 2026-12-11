#pragma once

#include <malloy/core/awaitable.hpp>
#include <malloy/core/error.hpp>
#include <malloy/core/http/request.hpp>

#include <expected>

namespace malloy::mock::http
{

    class connection
    {
    public:
        class request_generator
        {
        public:
            malloy::http::request_header<> header_;

            explicit request_generator(malloy::http::request_header<> header) :
                header_{std::move(header)} {}

            auto header() const -> const malloy::http::request_header<>&
            {
                return header_;
            }

            template<typename Body, typename Setup>
            malloy::awaitable< std::expected<malloy::http::request<Body>, malloy::error_code> >
            body(Setup s)
            {
                malloy::http::request<Body> r;
                r.base() = header_;
                s(r.body());

                co_return r;
            }

            template<typename Body>
            malloy::awaitable< std::expected<malloy::http::request<Body>, malloy::error_code> >
            body()
            {
                co_return malloy::http::request<Body>{ boost::beast::http::request<Body>{ header_ } };
            }
        };
    };

}    // namespace malloy::mock::http
