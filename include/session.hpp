#pragma once
#include <boost/asio.hpp>
#include <array>
#include <cstddef>
#include <memory>
#include <string>
#include <memory>
#include <deque>
#include <map>
#include <chrono>
#include <optional>
#include <functional>
#include "database.hpp"
namespace payment_gateway {
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
struct ParsedMessage;
class Session : public std::enable_shared_from_this<Session> {
public:
    Session(asio::io_context& io, tcp::endpoint destination);
    tcp::socket& client();
    void start();
private:
    void record_transaction(const ParsedMessage& msg,const char* direction, const std::string& local_code = "");
    void read_client();
    void read_authorizer();
    static void half_close(tcp::socket& socket);
    void finish_if_done();
    void stop();
    void observe_frames(std::string& pending, const char* data, std::size_t size, const char* direction);
    std::unique_ptr<Database> database_;
    tcp::socket client_;
    tcp::socket authorizer_;
    tcp::endpoint destination_;
    std::array<char,16384> to_authorizer_{};
    std::array<char,16384> to_client_{};
    std::string pending_requests_;
    std::string pending_responses_;
    bool client_eof_ = false;
    bool authorizer_eof_ = false;
    bool stopped_ = false;
    void queue_write(
    tcp::socket& socket,
    std::string frame,
    std::function<void()> on_sent = {});
    void write_next(tcp::socket& socket);

    struct QueuedFrame {
    std::string data;
    std::function<void()> on_sent;
    };


    std::deque<QueuedFrame> client_queue_;
std::deque<QueuedFrame> authorizer_queue_;
    void connect_authorizer();

    bool authorizer_connected_ = false;
    bool authorizer_connecting_ = false;
    asio::steady_timer connect_timer_;
    int upstream_timeout_ms_;

    using Clock = std::chrono::steady_clock;

    asio::steady_timer response_timer_;

    struct RequestTiming {
        Clock::time_point received;
        Clock::time_point deadline;
    };

    std::multimap<std::string, RequestTiming>
        outstanding_requests_;

void track_request(
    const ParsedMessage& msg,
    Clock::time_point received);
    std::optional<Clock::time_point>
    complete_request(const ParsedMessage& msg);
    void refresh_response_timer();
    static constexpr std::size_t max_queued_frames_ = 128;
};
void serve_client(tcp::socket::native_handle_type fd, tcp::endpoint destination);
}
