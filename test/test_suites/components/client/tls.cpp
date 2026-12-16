#include "../../../test.hpp"

#if MALLOY_FEATURE_TLS

#include "../../../coroutine_executor.hpp"
#include "../../../tls_data.hpp"

#include <malloy/client/controller.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/write.hpp>

#include <openssl/ssl.h>

#include <optional>
#include <thread>

namespace mc = malloy::client;

namespace
{
    /**
     * Minimal HTTPS server that only accepts one connection using a specific TLS version.
     */
    class tls_server
    {
    public:
        tls_server(const std::uint16_t port, const int tls_version) :
            m_acceptor{ m_ioc, { boost::asio::ip::make_address("127.0.0.1"), port } }
        {
            m_ctx.use_certificate_chain(boost::asio::buffer(malloy::tests::embedded::tls_cert.data(), malloy::tests::embedded::tls_cert.size()));
            m_ctx.use_private_key(boost::asio::buffer(malloy::tests::embedded::tls_key.data(), malloy::tests::embedded::tls_key.size()), boost::asio::ssl::context::pem);
            ::SSL_CTX_set_min_proto_version(m_ctx.native_handle(), tls_version);
            ::SSL_CTX_set_max_proto_version(m_ctx.native_handle(), tls_version);

            m_thread = std::jthread{ [this] {
                try {
                    boost::asio::ssl::stream<boost::asio::ip::tcp::socket> stream{ m_ioc, m_ctx };
                    m_acceptor.accept(stream.lowest_layer());
                    stream.handshake(boost::asio::ssl::stream_base::server);

                    boost::asio::streambuf buf;
                    boost::asio::read_until(stream, buf, "\r\n\r\n");
                    boost::asio::write(stream, boost::asio::buffer(std::string_view{ "HTTP/1.1 200 OK\r\nContent-Length: 2\r\nConnection: close\r\n\r\nok" }));

                    boost::system::error_code ec;
                    stream.shutdown(ec);
                    m_shutdown_ec = ec;
                }
                catch (const std::exception&) {
                    // The test checks the client side
                }
            } };
        }

        /**
         * Wait for the connection to be done and return the result of the TLS shutdown.
         */
        std::optional<boost::system::error_code>
        wait_shutdown()
        {
            m_thread.join();
            return m_shutdown_ec;
        }

    private:
        std::optional<boost::system::error_code> m_shutdown_ec;
        boost::asio::io_context m_ioc;
        boost::asio::ssl::context m_ctx{ boost::asio::ssl::context::tls_server };
        boost::asio::ip::tcp::acceptor m_acceptor;
        std::jthread m_thread;
    };
}

TEST_SUITE("client - https")
{

    TEST_CASE("TLS versions")
    {
        constexpr std::uint16_t port = 25141;

        int version = 0;
        SUBCASE("TLS 1.2") { version = TLS1_2_VERSION; }
        SUBCASE("TLS 1.3") { version = TLS1_3_VERSION; }

        tls_server server{ port, version };

        co_spawn([]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            mc::controller ctrl{ cfg };
            REQUIRE(ctrl.init_tls());
            ctrl.add_ca(std::string{ malloy::tests::embedded::tls_cert });

            auto session = start(ctrl);

            malloy::http::request<> req{ malloy::http::method::get, "127.0.0.1", port, "/" };
            auto resp = co_await ctrl.https_request(req);
            REQUIRE(resp);
            CHECK_EQ(resp->result(), malloy::http::status::ok);
        });

        // Client must have shut down the TLS connection properly (close_notify)
        const auto shutdown_ec = server.wait_shutdown();
        REQUIRE(shutdown_ec);
        CHECK_MESSAGE(!*shutdown_ec, shutdown_ec->message());
    }


    TEST_CASE("handshake error is reported")
    {
        constexpr std::uint16_t port = 25142;

        tls_server server{ port, TLS1_2_VERSION };

        co_spawn([]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            mc::controller ctrl{ cfg };
            REQUIRE(ctrl.init_tls());
            // Note: Not adding the test CA, verification must fail

            auto session = start(ctrl);

            malloy::http::request<> req{ malloy::http::method::get, "127.0.0.1", port, "/" };
            auto resp = co_await ctrl.https_request(req);
            CHECK_FALSE(resp);
        });
    }

    TEST_CASE("TLS without context")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            mc::controller ctrl{ cfg };

            // Note: No init_tls()
            auto session = start(ctrl);

            const auto resp = co_await ctrl.http_request("https://127.0.0.1:25168/");
            REQUIRE_FALSE(resp);
            CHECK_EQ(resp.error(), boost::system::errc::protocol_not_supported);

            const auto conn = co_await ctrl.ws_connect("wss://127.0.0.1:25168/");
            REQUIRE_FALSE(conn);
            CHECK_EQ(conn.error(), boost::system::errc::protocol_not_supported);

            CHECK_FALSE(ctrl.add_ca(std::string{ malloy::tests::embedded::tls_cert }));
        });
    }

    TEST_CASE("invalid certificates are reported, not thrown")
    {
        mc::controller::config cfg;
        cfg.logger = spdlog::default_logger();
        mc::controller ctrl{ cfg };
        REQUIRE(ctrl.init_tls());

        CHECK(ctrl.add_ca(std::string{ malloy::tests::embedded::tls_cert }));
        CHECK_FALSE(ctrl.add_ca("this is not a certificate"));
        CHECK_FALSE(ctrl.add_ca_file("/this/file/does/not/exist.pem"));
    }

}

#endif
