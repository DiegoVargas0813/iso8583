#include "session.hpp"
#include "logger.hpp"
#include "iso8583_parser.hpp"
#include <stdexcept>
#include <string>
#include <algorithm>
#include <unistd.h>
#include <ctime>
#include <cstdlib>
#include <cstdint>
#include <memory>
#include <chrono>
namespace payment_gateway {
namespace {
std::string now_utc() {
    const auto t=std::time(nullptr);
    std::tm tm{};
    gmtime_r(&t,&tm);
    char buffer[32];
    std::strftime(buffer,sizeof(buffer),"%Y-%m-%dT%H:%M:%SZ",&tm);
    return buffer;
}
std::string transaction_date(const std::string& mmdd) {
    if(mmdd.size()!=4 || mmdd.find_first_not_of("0123456789")!=std::string::npos)
        throw DatabaseError("invalid transaction date");
    const int mm=std::stoi(mmdd.substr(0,2)),dd=std::stoi(mmdd.substr(2,2));
    if(mm<1||mm>12||dd<1||dd>31)throw DatabaseError("invalid transaction date");
    std::time_t current=std::time(nullptr);
    std::tm now{};gmtime_r(&current,&now);
    std::tm candidate=now;
    candidate.tm_mon=mm-1;candidate.tm_mday=dd;
    candidate.tm_hour=12;candidate.tm_min=0;candidate.tm_sec=0;
    candidate.tm_isdst=0;
    std::time_t timestamp=timegm(&candidate);
    if(timestamp>current+15552000) candidate.tm_year-=1;
    else if(timestamp<current-15552000)candidate.tm_year+=1;
    candidate.tm_hour=12;
    timestamp=timegm(&candidate);
    std::tm checked{};gmtime_r(&timestamp,&checked);
    if(checked.tm_mon!=mm-1||checked.tm_mday!=dd)throw DatabaseError("invalid transaction date");
    char result[11];std::strftime(result,sizeof(result),"%Y-%m-%d",&checked);
    return result;
}
std::string right_trim(std::string v) {
    while(!v.empty() && v.back()==' ')v.pop_back();
    return v;
}
bool valid_luhn(const std::string& pan) {
    // Validate PAN length and numeric content.
    if (pan.size() < 13 || pan.size() > 19)
        return false;

    int sum = 0;
    bool double_digit = false;

    // Process digits from right to left.
    for (auto it = pan.rbegin(); it != pan.rend(); ++it) {
        if (*it < '0' || *it > '9')
            return false;

        int digit = *it - '0';

        if (double_digit) {
            digit *= 2;

            if (digit > 9)
                digit -= 9;
        }

        sum += digit;
        double_digit = !double_digit;
    }

    return sum % 10 == 0;
}
enum class PolicyAction {
    Forward,
    Reject,
    TechnicalFailure
};

struct PolicyResult {
    PolicyAction action;
    std::string code;
    std::string reason;
};
PolicyResult evaluate_policy(
    const ParsedMessage& msg, Database* database) {

    // Only apply policy to authorization and financial requests.
    if (msg.mti != "0100" && msg.mti != "0200")
        return {PolicyAction::Forward, "", "Policy not applicable"};

    // Check required policy fields.
    if (!msg.present[4] ||
        !msg.present[2] ||
        !msg.present[42]) {
        return {PolicyAction::Reject, "30", "Missing required field"};
    }

    // Amount validation.
    const auto& amount = msg.fields[4];

    if (amount.size() != 12 ||
        amount.find_first_not_of("0123456789") != std::string::npos) {
        return {PolicyAction::Reject, "30", "Invalid amount format"};
    }

    if (std::stoll(amount) >= 1000000) {
        return {PolicyAction::Reject, "61", "Amount limit exceeded"};
    }

    // PAN validation.
    if (!valid_luhn(msg.fields[2])) {
        return {PolicyAction::Reject, "14", "Invalid PAN"};
    }

    // Merchant validation.
    if (!database) {
        return {PolicyAction::TechnicalFailure, "", "Database unavailable"};
    }

    try {
        auto statement = database->prepare(
            "SELECT 1 FROM authorized_merchants "
            "WHERE merchant_ref = :merchant"
        );

        statement.bind(":merchant", msg.fields[42]);

        if (!statement.step()) {
            return {PolicyAction::Reject, "03", "Unregistered merchant"};
        }
    }
    catch (const DatabaseError&) {
        return {PolicyAction::TechnicalFailure, "", "Merchant lookup failed"};
    }

    // All policy checks passed.
    return {PolicyAction::Forward, "", "Policy checks passed"};
}
std::string compose_local_response(
    const ParsedMessage& request,
    const std::string& code) {

    ParsedMessage response{};

    // Determine the corresponding response MTI.
    if (request.mti == "0100")
        response.mti = "0110";
    else if (request.mti == "0200")
        response.mti = "0210";
    else
        throw ComposeError("Unsupported local response MTI");

    // Require reliable correlation information.
    if (!request.present[11] || !request.present[37])
        throw ComposeError("Missing correlation fields");

    // Copy selected non-sensitive transaction fields.
    for (unsigned de : {3, 4, 7, 11, 12, 13, 37, 41, 42, 49}) {
        if (request.present[de]) {
            response.present[de] = true;
            response.fields[de] = request.fields[de];
        }
    }

    // Set the local response code.
    response.present[39] = true;
    response.fields[39] = code;

    // Compose the ISO 8583 payload.
    static const Iso8583Parser codec{};
    const std::string payload = codec.compose(response);

    // Validate the payload size.
    if (payload.empty() || payload.size() > 65535)
        throw ComposeError("Invalid response payload size");

    // Add the two-byte TCP length prefix.
    const auto length = payload.size();

    std::string frame;
    frame.push_back(static_cast<char>((length >> 8) & 0xff));
    frame.push_back(static_cast<char>(length & 0xff));
    frame += payload;

    return frame;
}

enum class FrameResult {
    Incomplete,
    Complete,
    Invalid
};

FrameResult extract_frame(
    std::string& pending,
    std::string& frame) {

    constexpr std::size_t header_size = 2;
    constexpr std::size_t min_payload_size = 20;

    // Wait until the complete header is available.
    if (pending.size() < header_size)
        return FrameResult::Incomplete;

    // Decode the binary-2 length prefix.
    const auto b0 = static_cast<unsigned char>(pending[0]);
    const auto b1 = static_cast<unsigned char>(pending[1]);

    const std::size_t length =
        (static_cast<std::size_t>(b0) << 8U) | b1;

    // An ISO payload requires at least an MTI and bitmap.
    if (length < min_payload_size)
        return FrameResult::Invalid;

    // Wait until the complete payload arrives.
    if (pending.size() < header_size + length)
        return FrameResult::Incomplete;

    // Extract the original frame, including its header.
    frame = pending.substr(0, header_size + length);

    // Remove only the extracted frame.
    pending.erase(0, header_size + length);

    return FrameResult::Complete;
}

int upstream_timeout_ms() {
    constexpr int default_timeout = 1500;

    const char* value =
        std::getenv("ISO8583_UPSTREAM_TIMEOUT_MS");

    if (!value || !*value)
        return default_timeout;

    try {
        std::size_t consumed = 0;
        const int timeout = std::stoi(value, &consumed);

        if (consumed == std::string(value).size() &&
            timeout > 0 && timeout <= 60000) {
            return timeout;
        }
    }
    catch (const std::exception&) {
        // Fall back to the default.
    }

    return default_timeout;
}

std::string correlation_key(const ParsedMessage& msg) {
    std::string mti = msg.mti;

    // Normalize response MTIs.
    if (mti == "0110") mti = "0100";
    if (mti == "0210") mti = "0200";
    if (mti == "0230") mti = "0220";
    if (mti == "0430") mti = "0420";
    if (mti == "0810") mti = "0800";
    if (mti == "0830") mti = "0820";

    // Network management messages use STAN.
    if (mti == "0800" || mti == "0820") {
        if (!msg.present[11])
            return "";

        return mti + ":" + msg.fields[11];
    }

    // Financial messages use the existing correlation fields.
    if (!msg.present[11] ||
        !msg.present[37] ||
        !msg.present[13])
        return "";

    return mti + ":" +
           msg.fields[11] + ":" +
           msg.fields[37] + ":" +
           msg.fields[13];
}
}
void Session::record_transaction( const ParsedMessage& msg, const char* direction,const std::string& local_code) {
    if(!database_)return;
    static constexpr struct {const char* req;const char* response;const char* op;} types[]={
        {"0100","0110","AUTHORIZATION"},
        {"0200","0210","FINANCIAL"},
        {"0220","0230","ADVICE"},
        {"0420","0430","REVERSAL"}
    };
    const bool is_request=std::string(direction)=="request";
    const char* operation=nullptr;
    for(const auto& type:types){
        if(msg.mti==(is_request?type.req:type.response)) {operation=type.op;break;}
    }
    if(!operation)return;
    if(!msg.present[11]||!msg.present[37]||!msg.present[13])return;
    const std::string& stan=msg.fields[11];
    const std::string& rrn=msg.fields[37];
    const std::string day=transaction_date(msg.fields[13]);
    auto tx=database_->begin_transaction();
    if(is_request){
        auto existing=database_->prepare(
            "SELECT id FROM transactions WHERE stan=:stan AND rrn=:rrn "
            "AND transaction_date=:day AND operation=:operation LIMIT 1");
        existing.bind(":stan",std::string_view(stan));
        existing.bind(":rrn",std::string_view(rrn));
        existing.bind(":day",std::string_view(day));
        existing.bind(":operation",std::string_view(operation));
        if (existing.step()) {
            // Complete an existing pending transaction if rejected locally.
            if (!local_code.empty()) {
                auto update = database_->prepare(
                    "UPDATE transactions "
                    "SET status='DECLINED', outcome_code=:code, "
                    "completed_at=:completed "
                    "WHERE id=:id AND status='PENDING'"
                );

                update.bind(":code", local_code);
                update.bind(":completed", now_utc());
                update.bind(":id", existing.column_int64(0));

                (void)update.step();
            }

            tx.commit();
            return;
        }
        // Validate the amount before attempting to persist it.
        const bool valid_amount =
            msg.present[4] &&
            msg.fields[4].size() == 12 &&
            msg.fields[4].find_first_not_of("0123456789")
                == std::string::npos;

        const std::string amount =
            valid_amount ? msg.fields[4] : "";

        const bool local_decline = !local_code.empty();
        auto insert = database_->prepare(
            "INSERT INTO transactions("
            "stan,rrn,transaction_date,cardholder_ref,merchant_ref,"
            "operation,amount_minor,currency,status,outcome_code,"
            "created_at,completed_at) "
            "VALUES("
            ":stan,:rrn,:day,NULL,:merchant,:op,"
            "CAST(NULLIF(:amount,'') AS INTEGER),"
            ":currency,:status,NULLIF(:code,''),"
            ":created,NULLIF(:completed,''))"
        );
        insert.bind(":stan",std::string_view(stan));
        insert.bind(":rrn",std::string_view(rrn));
        insert.bind(":day",std::string_view(day));
        insert.bind(":merchant",std::string_view(msg.present[42]?right_trim(msg.fields[42]):""));
        insert.bind(":op",std::string_view(operation));
        insert.bind(":amount",amount);
        insert.bind(":currency",std::string_view(msg.present[49]?msg.fields[49]:""));
        const std::string received=now_utc();
        insert.bind(":created",std::string_view(received));
        
        insert.bind(":status",local_decline ? "DECLINED" : "PENDING");

        insert.bind(":code", local_code);

        insert.bind(":completed", local_decline ? received : "");
        (void)insert.step();
    } else {
        if(!msg.present[39])return;
        auto update=database_->prepare(
            "UPDATE transactions SET status=:status, outcome_code=:code,completed_at=:completed "
            "WHERE id=(SELECT id FROM transactions WHERE stan=:stan AND rrn=:rrn "
            "AND transaction_date=:day AND operation=:operation ORDER BY id DESC LIMIT 1) "
            "AND status='PENDING'");
        const std::string status=msg.fields[39]=="00"?"APPROVED":"DECLINED";
        update.bind(":status",std::string_view(status));
        update.bind(":code",std::string_view(msg.fields[39]));
        const std::string completed=now_utc();
        update.bind(":completed",std::string_view(completed));
        update.bind(":stan",std::string_view(stan));
        update.bind(":rrn",std::string_view(rrn));
        update.bind(":day",std::string_view(day));
        update.bind(":operation",std::string_view(operation));
        (void)update.step();
    }
    tx.commit();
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
            // DAY 4 TODO: persist request/response business data here.
            // Read ISO8583_DB_PATH (same file across workers), own a per-worker
            // Database, and correlate by STAN + RRN + transaction_date.
            // Never block forwarding on SQLite failure or log sensitive fields.
            try { record_transaction(message,direction); }
            catch(const std::exception& error){log(std::string("Database persistence failed: ")+error.what());}
            const auto count=std::count(message.present.begin(),message.present.end(),true);
            log(std::string(direction)+" ISO8583 MTI="+message.mti+" fields="+std::to_string(count));
        } catch(const ParseError& error) {log(std::string(direction)+" unparsed ISO8583 frame: "+error.what());}
        pending.erase(0,header_size+length);
    }
}
Session::Session(asio::io_context& io,
                 tcp::endpoint destination)
    : client_(io),
      authorizer_(io),
      destination_(destination),
      connect_timer_(io),
      upstream_timeout_ms_(upstream_timeout_ms()),
      response_timer_(io) {
    const char* path=std::getenv("ISO8583_DB_PATH");
    if(path && *path) {
        try {database_=std::make_unique<Database>(path);}
        catch(const std::exception& error){log(std::string("Database unavailable: ")+error.what());}
    }
}
tcp::socket& Session::client(){return client_;}
void Session::start() {
    read_client();
}
void Session::connect_authorizer() {
    if (stopped_ ||
        authorizer_connected_ ||
        authorizer_connecting_)
        return;

    authorizer_connecting_ = true;

    auto self = shared_from_this();

    // Start the connection deadline.
    connect_timer_.expires_after(
        std::chrono::milliseconds(upstream_timeout_ms_));

    connect_timer_.async_wait(
        [self](const boost::system::error_code& error) {
            if (!error &&
                !self->stopped_ &&
                self->authorizer_connecting_) {

                log("Authorizer connection timeout");
                self->stop();
            }
        }
    );

    authorizer_.async_connect(
        destination_,
        [self](const boost::system::error_code& error) {

            if (self->stopped_)
                return;

            // Connection attempt finished; cancel its deadline.
            self->connect_timer_.cancel();

            self->authorizer_connecting_ = false;

            if (error) {
                log("Authorizer connection failed");
                self->stop();
                return;
            }

            self->authorizer_connected_ = true;

            log("Authorizer connected");

            // Start receiving upstream responses.
            self->read_authorizer();

            // Send requests accumulated during connection.
            self->write_next(self->authorizer_);
        }
    );
}
void Session::read_client() {
    auto self = shared_from_this();

    client_.async_read_some(
        asio::buffer(to_authorizer_),
        [self](const boost::system::error_code& error,
               std::size_t bytes) {

            if (self->stopped_)
                return;

            if (error == asio::error::eof) {
                if (!self->pending_requests_.empty()) {
                    log("Truncated request frame");
                    self->stop();
                    return;
                }

                self->client_eof_ = true;
                self->finish_if_done();
                return;
            }

            if (error) {
                log("Client read failed");
                self->stop();
                return;
            }

            // Accumulate incoming TCP bytes.
            self->pending_requests_.append(
                self->to_authorizer_.data(), bytes);

            static const Iso8583Parser parser{};
            std::string frame;

            while (!self->stopped_) {
                const auto result = extract_frame(
                    self->pending_requests_, frame);

                if (result == FrameResult::Incomplete)
                    break;

                if (result == FrameResult::Invalid) {
                    log("Invalid request frame length");
                    self->stop();
                    return;
                }

                try {
                    const auto received = Clock::now();
                    const auto msg = parser.parse(frame.substr(2));

                    const auto decision = evaluate_policy(
                        msg, self->database_.get());

                    log("MTI=" + msg.mti +
                        " Policy=" + decision.reason);

                    if (decision.action == PolicyAction::TechnicalFailure) {
                        self->stop();
                        return;
                    }

                    if (decision.action == PolicyAction::Reject) {
                        auto response = compose_local_response(
                            msg, decision.code);

                        // Persist the local rejection.
                        self->record_transaction(
                            msg, "request", decision.code);

                        // Return the response without contacting the authorizer.
                        self->queue_write(
                            self->client_, std::move(response));
                        const auto elapsed =
                        std::chrono::duration_cast<std::chrono::milliseconds>(
                            Clock::now() - received
                        ).count();

                    log("Outcome=LOCAL_REJECT"
                        " DE39=" + decision.code +
                        " Latency_ms=" + std::to_string(elapsed));
                    }
                    else {
                        self->record_transaction(msg, "request");

                        self->track_request(msg, received);

                        self->queue_write(
                            self->authorizer_, std::move(frame));
                    }
                }
                catch (const std::exception&) {
                    log("Request processing failed");
                    self->stop();
                    return;
                }
            }

            self->read_client();
        }
    );
}
void Session::queue_write(
    tcp::socket& socket,
    std::string frame,
    std::function<void()> on_sent) {

    if (stopped_)
        return;

    auto& queue = (&socket == &client_)
        ? client_queue_
        : authorizer_queue_;

    // Prevent unlimited growth of outgoing queues.
    if (queue.size() >= max_queued_frames_) {
        log("Write queue capacity exceeded");
        stop();
        return;
    }

    const bool writing = !queue.empty();

    queue.push_back({
    std::move(frame),
    std::move(on_sent)
});

    // Start writing only if no write is already active.
    // Establish the upstream connection when required.
    if (&socket == &authorizer_ && !authorizer_connected_) {
        connect_authorizer();
        return;
    }

    // Start writing if no write is already active.
    if (!writing)
        write_next(socket);
    }
void Session::write_next(tcp::socket& socket) {
    auto& queue = (&socket == &client_)
        ? client_queue_
        : authorizer_queue_;

    if (stopped_ || queue.empty())
        return;

    auto self = shared_from_this();
    auto* destination = &socket;

    asio::async_write(
        socket,
        asio::buffer(queue.front().data),
        [self, destination](
            const boost::system::error_code& error,
            std::size_t) {

            if (self->stopped_)
                return;

            if (error) {
                self->stop();
                return;
            }

            auto& queue = (destination == &self->client_)
                ? self->client_queue_
                : self->authorizer_queue_;

            // Remove the successfully transmitted frame.
            // Retrieve the completion callback before removing the frame.
            auto on_sent = std::move(queue.front().on_sent);

            queue.pop_front();

            // Execute only after successful transmission.
            if (on_sent)
                on_sent();

            self->write_next(*destination);
            self->finish_if_done();
        }
    );
}
void Session::read_authorizer() {
    auto self = shared_from_this();

    authorizer_.async_read_some(
        asio::buffer(to_client_),
        [self](const boost::system::error_code& error,
               std::size_t bytes) {

            if (self->stopped_)
                return;

            if (error == asio::error::eof) {
                if (!self->pending_responses_.empty()) {
                    log("Truncated response frame");
                    self->stop();
                    return;
                }

                self->authorizer_eof_ = true;
                self->finish_if_done();
                return;
            }

            if (error) {
                log("Authorizer read failed");
                self->stop();
                return;
            }

            self->pending_responses_.append(
                self->to_client_.data(), bytes);

            static const Iso8583Parser parser{};
            std::string frame;

            while (!self->stopped_) {
                const auto result = extract_frame(
                    self->pending_responses_, frame);

                if (result == FrameResult::Incomplete)
                    break;

                if (result == FrameResult::Invalid) {
                    log("Invalid response frame length");
                    self->stop();
                    return;
                }

                try {
                    const auto msg = parser.parse(frame.substr(2));

                    const auto received = self->complete_request(msg);

                    self->record_transaction(msg, "response");

                    const std::string code =
                        msg.present[39] ? msg.fields[39] : "N/A";

                    self->queue_write(
                        self->client_,
                        std::move(frame),
                        [received, code]() {
                            if (!received)
                                return;

                            const auto elapsed =
                                std::chrono::duration_cast<
                                    std::chrono::milliseconds>(
                                        Clock::now() - *received
                                    ).count();

                            log("Outcome=UPSTREAM_RESPONSE"
                                " DE39=" + code +
                                " Latency_ms=" + std::to_string(elapsed));
                        }
                    );
                }
                catch (const std::exception&) {
                    log("Response processing failed");
                    self->stop();
                    return;
                }
            }
            
            self->read_authorizer();
        }
    );
}
void Session::half_close(tcp::socket& socket) {
    boost::system::error_code ignored;
    socket.shutdown(tcp::socket::shutdown_send,ignored);
}
void Session::finish_if_done() {
    if (stopped_)
        return;

    // Finish sending requests before shutting down upstream writes.
    if (client_eof_ &&
        authorizer_connected_ &&
        authorizer_queue_.empty()) {

        half_close(authorizer_);
    }

    // Finish sending responses before shutting down client writes.
    if (authorizer_eof_ && client_queue_.empty()) {
        half_close(client_);
    }

    // Close sessions that only processed local requests.
    if (client_eof_ &&
        !authorizer_connected_ &&
        !authorizer_connecting_ &&
        client_queue_.empty() &&
        authorizer_queue_.empty()) {

        stop();
        return;
    }

    // Close once both sides finish and all writes are complete.
    if (client_eof_ &&
        authorizer_eof_ &&
        client_queue_.empty() &&
        authorizer_queue_.empty()) {

        stop();
    }
}
void Session::stop(){
    if(stopped_)return;
    stopped_=true;
    boost::system::error_code ignored;
    client_.close(ignored);
    authorizer_.close(ignored);
    connect_timer_.cancel();
    response_timer_.cancel();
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
void Session::track_request(
    const ParsedMessage& msg,
    Clock::time_point received) {
    if (msg.mti != "0100" &&
        msg.mti != "0200" &&
        msg.mti != "0220" &&
        msg.mti != "0420" &&
        msg.mti != "0800" &&
        msg.mti != "0820")
        return;

    const auto key = correlation_key(msg);
    if (key.empty()) {
        log("Request cannot be correlated for timeout tracking");
        return;
    }

    // Store the individual request deadline.
    outstanding_requests_.emplace(
        key,
        RequestTiming{
            received,
            Clock::now() +
                std::chrono::milliseconds(upstream_timeout_ms_)
        }
    );

    refresh_response_timer();
}
std::optional<Session::Clock::time_point>
Session::complete_request(const ParsedMessage& msg) {
    if (msg.mti != "0110" &&
        msg.mti != "0210" &&
        msg.mti != "0230" &&
        msg.mti != "0430" &&
        msg.mti != "0810" &&
        msg.mti != "0830")
        return std::nullopt;

    const auto key = correlation_key(msg);
    const auto it = outstanding_requests_.find(key);

    if (it == outstanding_requests_.end())
        return std::nullopt;

    // Preserve the original request reception time.
    const auto received = it->second.received;

    outstanding_requests_.erase(it);
    refresh_response_timer();

    return received;
}
void Session::refresh_response_timer() {
    response_timer_.cancel();

    if (stopped_ || outstanding_requests_.empty())
        return;

    // Find the earliest outstanding deadline.
    const auto earliest = std::min_element(
        outstanding_requests_.begin(),
        outstanding_requests_.end(),
        [](const auto& a, const auto& b) {
            return a.second.deadline < b.second.deadline;
        }
    );

    response_timer_.expires_at(earliest->second.deadline);

    auto self = shared_from_this();

    response_timer_.async_wait(
        [self](const boost::system::error_code& error) {
            if (!error && !self->stopped_) {
                const auto now = Clock::now();

                for (const auto& entry :
                     self->outstanding_requests_) {
                    if (entry.second.deadline <= now) {
                        log("Authorizer response timeout");
                        self->stop();
                        return;
                    }
                }
            }
        }
    );
}
}
