#include "database.hpp"

#include <utility>
#include <cctype>
#include <limits>

namespace payment_gateway {

Database::Database(const std::string& filename) {
    sqlite3* db = nullptr;

    int rc = sqlite3_open_v2(
        filename.c_str(),
        &db,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
        nullptr
    );

    if (rc != SQLITE_OK) {
        std::string error = db ? sqlite3_errmsg(db) : "Open failed";

        if (db)
            sqlite3_close(db);

        throw DatabaseError(error);
    }

    // Configure the connection.
    rc = sqlite3_busy_timeout(db, 5000);

    if (rc != SQLITE_OK) {
        std::string error = sqlite3_errmsg(db);
        sqlite3_close(db);
        throw DatabaseError(error);
    }

    // Transfer the successfully opened connection.
    db_ = db;

    try {
        execute_trusted("PRAGMA foreign_keys = ON");
    }
    catch (...) {
        sqlite3_close(db_);
        db_ = nullptr;
        throw;
    }
}
Database::~Database() noexcept {
    if (db_ != nullptr) {
        sqlite3_close(db_);
    }
}
Statement Database::prepare(const std::string& sql) {

    sqlite3_stmt* st = nullptr;
    const char* tail = nullptr;

    // Reject embedded null bytes that could hide trailing SQL.
    if (sql.find('\0') != std::string::npos) {
        throw DatabaseError("Invalid SQL string");
    }

    // Prepare the SQL statement.
    int rc = sqlite3_prepare_v2( db_, sql.c_str(), -1, &st, &tail);

    // Check whether preparation succeeded.
    if (rc != SQLITE_OK) {
        throw DatabaseError(sqlite3_errmsg(db_));
    }

    // Reject empty statements.
    if (st == nullptr) {
        throw DatabaseError("Empty SQL statement");
    }

    // Transfer ownership to our RAII wrapper.
    Statement statement(st);

    // Skip trailing whitespace.
    while (*tail != '\0' &&
           std::isspace(static_cast<unsigned char>(*tail))) {
        ++tail;
    }

    // Reject additional SQL content.
    if (*tail != '\0') {
        throw DatabaseError("Unexpected trailing SQL");
    }

    return statement;
}

void Database::execute_trusted(const std::string& sql) {
    char* error = nullptr;

    int rc = sqlite3_exec(
        db_,
        sql.c_str(),
        nullptr,
        nullptr,
        &error
    );

    // Handle execution errors.
    if (rc != SQLITE_OK) {
        std::string msg = error ? error : sqlite3_errmsg(db_);
        sqlite3_free(error);

        throw DatabaseError(msg);
    }
}
Transaction Database::begin_transaction() {
    // Start the SQLite transaction.
    execute_trusted("BEGIN IMMEDIATE");

    // Return the RAII transaction guard.
    return Transaction(*this);
}
std::int64_t Database::last_insert_id() const {
    return sqlite3_last_insert_rowid(db_);
}
int Database::changes() const {
    return sqlite3_changes(db_);
}

Statement::Statement(sqlite3_stmt* statement) noexcept : statement_(statement) {}
Statement::~Statement() noexcept {
    // Release the owned prepared statement.
    if (statement_ != nullptr) {
        sqlite3_finalize(statement_);
    }
}
Statement::Statement(Statement&& other) noexcept : statement_(other.statement_) {
    other.statement_ = nullptr;
}
Statement& Statement::operator=(Statement&& other) noexcept {
    // Prevent self-assignment.
    if (this != &other) {

        // Release the currently owned statement.
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
        }

        // Transfer ownership.
        statement_ = other.statement_;

        // Remove ownership from the original object.
        other.statement_ = nullptr;
    }

    return *this;
}
void Statement::bind(int index, std::int64_t value) {
    // Validate the parameter index.
    if (index < 1 || index > sqlite3_bind_parameter_count(statement_)) {
        throw DatabaseError("Invalid parameter index");
    }

    int rc = sqlite3_bind_int64(statement_, index, value);

    if (rc != SQLITE_OK) {
        throw DatabaseError("Failed to bind integer");
    }
}

void Statement::bind(int index, std::string_view value) {
    if (index < 1 || index > sqlite3_bind_parameter_count(statement_)) {
        throw DatabaseError("Invalid parameter index");
    }

    // SQLite expects the text length as an int.
    if (value.size() > std::numeric_limits<int>::max()) {
        throw DatabaseError("Text value too large");
    }

    int rc = sqlite3_bind_text(
        statement_,
        index,
        value.empty() ? "" : value.data(),
        static_cast<int>(value.size()),
        SQLITE_TRANSIENT
    );

    if (rc != SQLITE_OK) {
        throw DatabaseError("Failed to bind text");
    }
}

void Statement::bind_null(int index) {
    if (index < 1 || index > sqlite3_bind_parameter_count(statement_)) {
        throw DatabaseError("Invalid parameter index");
    }

    int rc = sqlite3_bind_null(statement_, index);

    if (rc != SQLITE_OK) {
        throw DatabaseError("Failed to bind NULL");
    }
}

void Statement::bind(std::string_view name, std::int64_t value) {
    // Convert the name into a null-terminated string.
    std::string zName(name);

    // Retrieve the parameter index.
    int index = sqlite3_bind_parameter_index(
        statement_, zName.c_str()
    );

    // SQLite returns zero if the parameter does not exist.
    if (index == 0) {
        throw DatabaseError("Unknown parameter name");
    }

    // Reuse the positional integer binding function.
    bind(index, value);
}

void Statement::bind(std::string_view name, std::string_view value) {
    std::string zName(name);

    int index = sqlite3_bind_parameter_index(
        statement_, zName.c_str()
    );

    if (index == 0) {
        throw DatabaseError("Unknown parameter name");
    }

    // Reuse the positional text binding function.
    bind(index, value);
}

bool Statement::step() {
    // Ensure the statement is valid.
    if (statement_ == nullptr) {
        throw DatabaseError("Invalid statement");
    }

    int rc = sqlite3_step(statement_);

    // A result row is available.
    if (rc == SQLITE_ROW) {
        return true;
    }

    // Statement execution has finished.
    if (rc == SQLITE_DONE) {
        return false;
    }

    // Retrieve the owning database connection and its error.
    throw DatabaseError(
        sqlite3_errmsg(sqlite3_db_handle(statement_))
    );
}

std::int64_t Statement::column_int64(int column) const {
    // Validate the statement and column index.
    if (statement_ == nullptr || column < 0 ||
        column >= sqlite3_data_count(statement_)) {
        throw DatabaseError("Invalid column index or statement");
    }

    // Retrieve the integer value.
    return sqlite3_column_int64(statement_, column);
}
std::string Statement::column_text(int column) const {
    if (statement_ == nullptr || column < 0 ||
        column >= sqlite3_data_count(statement_)) {
        throw DatabaseError("Invalid column index or statement");
    }

    // Retrieve the text from SQLite.
    const unsigned char* value =
        sqlite3_column_text(statement_, column);

    // Handle NULL values.
    if (value == nullptr) {
        if (column_is_null(column)) {
            return "";
        }

        throw DatabaseError("Failed to retrieve column text");
    }

    // Retrieve the length in bytes.
    int length = sqlite3_column_bytes(statement_, column);

    // Copy the text into a C++ string.
    return std::string(
        reinterpret_cast<const char*>(value),
        length
    );
}
bool Statement::column_is_null(int column) const {
    if (statement_ == nullptr || column < 0 ||
        column >= sqlite3_data_count(statement_)) {
        throw DatabaseError("Invalid column index or statement");
    }

    return sqlite3_column_type(statement_, column) == SQLITE_NULL;
}
void Statement::reset() {
    if (statement_ == nullptr) {
        throw DatabaseError("Invalid statement");
    }

    // Reset the statement for another execution.
    int rc = sqlite3_reset(statement_);

    if (rc != SQLITE_OK) {
        throw DatabaseError("Failed to reset statement");
    }

    // Remove previously bound parameter values.
    rc = sqlite3_clear_bindings(statement_);

    if (rc != SQLITE_OK) {
        throw DatabaseError("Failed to clear bindings");
    }
}

Transaction::Transaction(Database& database) : database_(&database), active_(true) {}
Transaction::~Transaction() noexcept {
    if (active_ && database_ != nullptr) {
        try {
            rollback();
        }
        catch (...) {
            // Optionally log a sanitized rollback error.
            // Never allow exceptions to escape the destructor.
        }
    }
}
Transaction::Transaction(Transaction&& other) noexcept
    : database_(other.database_), active_(other.active_) {
    other.database_ = nullptr; other.active_ = false;
}
Transaction& Transaction::operator=(Transaction&& other) noexcept {
    // Prevent self-assignment.
    if (this != &other) {

        // Roll back the currently owned transaction.
        if (active_ && database_ != nullptr) {
            try {
                rollback();
            }
            catch (...) {
                // Optionally log a sanitized rollback error.
                // Preserve ownership if cleanup fails.
                return *this;
            }
        }

        // Transfer ownership.
        database_ = other.database_;
        active_ = other.active_;

        // Remove ownership from the original object.
        other.database_ = nullptr;
        other.active_ = false;
    }

    return *this;
}
void Transaction::commit() {
    // Ensure the transaction is active.
    if (!active_ || database_ == nullptr) {
        throw DatabaseError("No active transaction");
    }

    // Commit the changes to the database.
    database_->execute_trusted("COMMIT");

    // Mark the transaction as inactive.
    active_ = false;
}
void Transaction::rollback() {
    // Ensure the transaction is active.
    if (!active_ || database_ == nullptr) {
        throw DatabaseError("No active transaction");
    }

    // Undo the changes made during the transaction.
    database_->execute_trusted("ROLLBACK");

    // Mark the transaction as inactive.
    active_ = false;
}

} // namespace payment_gateway
