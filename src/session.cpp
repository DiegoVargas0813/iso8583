#include "session.hpp"
#include "logger.hpp"
#include "iso8583_parser.hpp"
#include <stdexcept>
#include <string>
#include <algorithm>
#include <unistd.h>
#include <cstdlib>
#include <ctime>
#include <iomanip>
#include <sstream>
namespace payment_gateway {

static std::string utc_timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);

    std::ostringstream result;
    result << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");

    return result.str();
}


static std::string format_date(const std::string& date) {
    if (date.size() != 4 ||
        date.find_first_not_of("0123456789") != std::string::npos) {
        throw DatabaseError("Invalid transaction date");
    }

    const std::time_t now = std::time(nullptr);
    std::tm utc{};
    gmtime_r(&now, &utc);

    int year = utc.tm_year + 1900;

    // Resolve transactions around the year boundary.
    int month = std::stoi(date.substr(0, 2));

    if (utc.tm_mon == 0 && month == 12)
        --year;
    else if (utc.tm_mon == 11 && month == 1)
        ++year;

    return std::to_string(year) + "-" +
           date.substr(0, 2) + "-" + date.substr(2, 2);
}

static std::string trim_right(std::string value) {
    value.erase(value.find_last_not_of(' ') + 1);
    return value;
}

static std::string get_operation(const std::string& mti) {
    if (mti == "0100" || mti == "0110")
        return "AUTHORIZATION";

    if (mti == "0200" || mti == "0210")
        return "FINANCIAL";

    if (mti == "0220" || mti == "0230")
        return "ADVICE";

    if (mti == "0420" || mti == "0430")
        return "REVERSAL";

    return "";
}

static bool is_financial_request(const std::string& mti) {
    return mti == "0100" || mti == "0200" ||
           mti == "0220" || mti == "0420";
}

static bool is_financial_response(const std::string& mti) {
    return mti == "0110" || mti == "0210" ||
           mti == "0230" || mti == "0430";
}

static std::string get_field(const ParsedMessage& message,
                             unsigned de) {
    if (de >= message.present.size() || !message.present[de]) {
        return "";
    }

    return message.fields[de];
}

void Session::observe_frames(std::string& pending,const char* data,std::size_t size,const char* direction) {
    constexpr std::size_t header_size=2;
    constexpr std::size_t max_frame_size=65535;
    pending.append(data,size);
    static const Iso8583Parser parser{};
    while(pending.size()>=header_size) {
        const auto b0=static_cast<unsigned char>(pending[0]);
        const auto b1=static_cast<unsigned char>(pending[1]);
        const std::size_t length=(static_cast<std::size_t>(b0)<<8U)|b1;
        if(length==0 || length>max_frame_size){log(std::string(direction)+" invalid frame length");pending.clear();return;}
        if(pending.size()-header_size<length)return;
        const std::string payload=pending.substr(header_size,length);
        try {
            const auto message=parser.parse(payload);
            const auto operation = get_operation(message.mti);

            if (database_ && !operation.empty()) {
                if (is_financial_request(message.mti)) {
                    const auto stan = get_field(message, 11);
                    const auto rrn = get_field(message, 37);
                    const auto date = get_field(message, 13);
                    const auto merchant = get_field(message, 42);
                    const auto amount = get_field(message, 4);
                    const auto currency = get_field(message, 49);

                    // Required correlation fields.
                    if (stan.empty() || rrn.empty() || date.empty()) {
                        log("Missing transaction correlation fields");
                    }
                    else {
                        try {
                            // Acquire the write lock before checking for duplicates.
                            auto transaction = database_->begin_transaction();

                            auto check = database_->prepare(
                                "SELECT id FROM transactions "
                                "WHERE stan = :stan "
                                "AND rrn = :rrn "
                                "AND transaction_date = :day "
                                "AND operation = :operation"
                            );

                            check.bind(":stan", stan);
                            check.bind(":rrn", rrn);
                            check.bind(":day", format_date(date));
                            check.bind(":operation", operation);

                            const bool exists = check.step();
                            check.reset();
                            if (!exists) {
                                auto st = database_->prepare(
                                    "INSERT INTO transactions ("
                                    "stan, rrn, transaction_date, merchant_ref, "
                                    "operation, amount_minor, currency, status, created_at"
                                    ") VALUES ("
                                    ":stan, :rrn, :day, :merchant, "
                                    ":operation, :amount, :currency, 'PENDING', :created"
                                    ")"
                                );

                                st.bind(":stan", stan);
                                st.bind(":rrn", rrn);
                                st.bind(":day", format_date(date));
                                constexpr int kMerchant = 4;

                                const auto merchant_ref = trim_right(merchant);

                                if (merchant_ref.empty()) {
                                    st.bind_null(kMerchant);
                                }
                                else {
                                    st.bind(":merchant", merchant_ref);
                                }
                                st.bind(":operation", operation);
                                constexpr int kCurrency = 7;

                                if (currency.empty()) {
                                    st.bind_null(kCurrency);
                                }
                                else {
                                    st.bind(":currency", currency);
                                }
                                st.bind(":created", utc_timestamp());

                                if (amount.empty()) {
                                    constexpr int kAmount = 6;
                                    st.bind_null(kAmount);
                                }
                                else {
                                    if (amount.find_first_not_of("0123456789")
                                        != std::string::npos) {
                                        throw DatabaseError("Invalid transaction amount");
                                    }

                                    st.bind(":amount", std::stoll(amount));
                                }

                                st.step();

                                log("PENDING transaction inserted");
                            } else {
                                log("Duplicate transaction detected");
                            }
                            transaction.commit();
                        }
                        catch (const std::exception&) {
                            log("Transaction insertion failed");
                        }
                    }
                }
                else if (is_financial_response(message.mti)) {
                    const auto stan = get_field(message, 11);
                    const auto rrn = get_field(message, 37);
                    const auto date = get_field(message, 13);
                    const auto code = get_field(message, 39);

                    if (stan.empty() || rrn.empty() ||
                        date.empty() || code.size() != 2) {
                        log("Missing response correlation fields or invalid code");
                    }
                    else {
                        try {
                            const std::string status =
                                code == "00" ? "APPROVED" : "DECLINED";

                            auto st = database_->prepare(
                                "UPDATE transactions SET "
                                "status = :status, "
                                "outcome_code = :code, "
                                "completed_at = :completed "
                                "WHERE stan = :stan "
                                "AND rrn = :rrn "
                                "AND transaction_date = :day "
                                "AND operation = :operation "
                                "AND status = 'PENDING' "
                                "AND ("
                                    "SELECT COUNT(*) FROM transactions "
                                    "WHERE stan = :stan "
                                    "AND rrn = :rrn "
                                    "AND transaction_date = :day "
                                    "AND operation = :operation"
                                ") = 1"
                            );

                            st.bind(":status", status);
                            st.bind(":code", code);
                            st.bind(":completed", utc_timestamp());
                            st.bind(":stan", stan);
                            st.bind(":rrn", rrn);
                            st.bind(":day", format_date(date));
                            st.bind(":operation", operation);

                            st.step();

                            if (database_->changes() == 0) {
                                log("No matching pending transaction");
                            }
                            else {
                                log("Transaction updated: " + status);
                            }
                        }
                        catch (const std::exception&) {
                            log("Transaction update failed");
                        }
                    }
                }
            }
            const auto count=std::count(message.present.begin(),message.present.end(),true);
            log(std::string(direction)+" ISO8583 MTI="+message.mti+" fields="+std::to_string(count));
        } catch(const ParseError& error) {log(std::string(direction)+" unparsed ISO8583 frame: "+error.what());}
        pending.erase(0,header_size+length);
    }
}
Session::Session(asio::io_context& io, tcp::endpoint destination)
    : client_(io), authorizer_(io), destination_(destination) {

    // Retrieve the database path from the environment.
    const char* path = std::getenv("ISO8583_DB_PATH");

    if (path != nullptr && *path != '\0') {
        try {
            database_ = std::make_unique<Database>(path);
            log("Database connection established");
        }
        catch (const std::exception&) {
            log("Database connection failed");
        }
    }
}
tcp::socket& Session::client(){return client_;}
void Session::start() {
    boost::system::error_code error;
    authorizer_.connect(destination_,error);
    if(error){log("Authorizer connection failed: "+error.message());stop();return;}
    read_client();read_authorizer();
}
void Session::read_client() {
    auto self=shared_from_this();
    client_.async_read_some(asio::buffer(to_authorizer_),[self](const boost::system::error_code& error,std::size_t bytes){
        if(self->stopped_)return;
        if(error==asio::error::eof){self->client_eof_=true;self->half_close(self->authorizer_);self->finish_if_done();}
        else if(error){self->stop();}
        else {
            self->observe_frames(self->pending_requests_,self->to_authorizer_.data(),bytes,"request");
            asio::async_write(self->authorizer_,asio::buffer(self->to_authorizer_.data(),bytes),[self](const boost::system::error_code& write_error,std::size_t){
                if(write_error)self->stop();
                else if(!self->stopped_)self->read_client();
            });
        }
    });
}
void Session::read_authorizer() {
    auto self=shared_from_this();
    authorizer_.async_read_some(asio::buffer(to_client_),[self](const boost::system::error_code& error,std::size_t bytes){
        if(self->stopped_)return;
        if(error==asio::error::eof){self->authorizer_eof_=true;self->half_close(self->client_);self->finish_if_done();}
        else if(error){self->stop();}
        else {
            self->observe_frames(self->pending_responses_,self->to_client_.data(),bytes,"response");
            asio::async_write(self->client_,asio::buffer(self->to_client_.data(),bytes),[self](const boost::system::error_code& write_error,std::size_t){
                if(write_error)self->stop();
                else if(!self->stopped_)self->read_authorizer();
            });
        }
    });
}
void Session::half_close(tcp::socket& socket) {
    boost::system::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send,ignored);
}
void Session::finish_if_done(){if(client_eof_ && authorizer_eof_)stop();}
void Session::stop(){
    if(stopped_)return;
    stopped_=true;
    boost::system::error_code ignored;
    client_.close(ignored);
    authorizer_.close(ignored);
}
void serve_client(tcp::socket::native_handle_type fd,tcp::endpoint destination){
    try {
        asio::io_context io;
        auto session=std::make_shared<Session>(io,destination);
        boost::system::error_code error;
        session->client().assign(tcp::v4(),fd,error);
        if(error){::close(fd);throw std::runtime_error("Socket assignment: "+error.message());}
        session->start();io.run();
    }catch(const std::exception& error){log(std::string("Session failure: ")+error.what());}
}
}
