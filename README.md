# ISO 8583 Gateway – Transaction Persistence

## Project Overview

Week 10 – Day 4 assignment.

This project extends the Day 3 TCP gateway by integrating SQLite transaction persistence. The gateway records financial transaction attempts and their outcomes while remaining a transparent bidirectional TCP proxy.

## Features

- ISO 8583 message parsing.
- SQLite database access using C++17 RAII.
- Prepared SQL statements and parameter binding.
- Financial transaction persistence.
- Request and response correlation using STAN, RRN, transaction date and operation type.
- Duplicate transaction prevention.
- Concurrent client handling with independent database connections.
- Database error handling without interrupting TCP forwarding.

## Dependencies

- Linux / WSL2
- C++17
- CMake
- Boost.Asio
- SQLite3
- Python 3

## Build Instructions

From the project directory, execute:

```bash
cmake -S . -B build -DBUILD_TESTING=ON
cmake --build build -j2
```

The resulting executable is located at `./build/gateway`.

## Database Initialization

Initialize the SQLite database using the provided script:

```bash
python3 tools/init_database.py --db /tmp/day04-transactions.sqlite
```

Configure the database path through the environment variable:

```bash
export ISO8583_DB_PATH=/tmp/day04-transactions.sqlite
```

To initialize an empty test database:

```bash
python3 tools/init_database.py --db /tmp/day04-transactions.sqlite --reset
```

**Warning:** The `--reset` option removes existing data from the specified database.

## Running the Gateway

```bash
./build/gateway 127.0.0.1:8500 127.0.0.1:8501
```

- `127.0.0.1:8500`: Gateway listening address.
- `127.0.0.1:8501`: Authorizer destination address.

## Transaction Persistence

The following ISO 8583 messages are supported for financial persistence:

| Request MTI | Response MTI | Operation |
|---|---|---|
| 0100 | 0110 | AUTHORIZATION |
| 0200 | 0210 | FINANCIAL |
| 0220 | 0230 | ADVICE |
| 0420 | 0430 | REVERSAL |

Transactions are initially recorded with a `PENDING` status.

When a corresponding response is received, the transaction status is updated according to DE39:

- `APPROVED`: Response code 00.
- `DECLINED`: Any other received response code.
- `PENDING`: No response received.

Network management messages do not generate financial records. Sensitive payment data is not persisted.

## Testing

### Parser Tests

```bash
ctest --test-dir build --output-on-failure
```

### Gateway Integration Tests

```bash
python3 tests/test_gateway_integration.py --gateway ./build/gateway
```

### Transaction Persistence Tests

```bash
python3 tests/public/test_persistence.py --gateway ./build/gateway
```

## Test Results

| Test Suite | Result |
|---|---|
| Parser tests | PASS |
| Gateway integration tests | PASS |
| Public transaction persistence tests | PASS |

All supplied public test suites passed successfully.
