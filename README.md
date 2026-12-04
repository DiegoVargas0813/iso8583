# ISO 8583 Gateway — Week 10, Day 5

## Overview

This project implements a TCP-based ISO 8583 payment gateway in C++17 using Boost.Asio and SQLite.

The gateway performs local transaction validation before forwarding eligible requests to an upstream authorizer. Transactions that fail local policy checks receive a gateway-generated decline response without reaching the authorizer.

## Features

- Asynchronous TCP communication using Boost.Asio.
- Binary-2 TCP message framing.
- ISO 8583 message parsing and composition.
- Local transaction policy validation.
- Automatic generation of local decline responses.
- SQLite transaction persistence and response correlation.
- Configurable database and upstream timeouts.
- Bounded outgoing message queues.
- Local and upstream latency measurements.
- Independent client sessions.
- Sanitized diagnostic logging.

## Local Policy Rules

The following rules apply to authorization (0100) and financial (0200) requests in the specified order:

| Rule | Requirement | Decline code |
|---|---|---|
| Amount | Less than 1,000,000 minor units | 61 |
| PAN | Valid length, numeric content and Luhn checksum | 14 |
| Merchant | Registered in the authorized_merchants table | 03 |

Missing required policy fields result in response code 30 when a reliable response can be composed.

Transactions that pass all policy checks are forwarded unchanged to the upstream authorizer, which determines the final transaction outcome.

## Dependencies

- C++17 compatible compiler
- CMake
- Boost.Asio
- SQLite3
- Python 3 (for automated testing)

## Build Instructions

From the project root directory:

```bash
cmake -S . -B build
cmake --build build -j2
```

## Database Initialization

Initialize an SQLite database using the supplied `schema.sql` file:

```bash
sqlite3 gateway.sqlite < schema.sql
```

The schema includes the transactions table and the authorized merchants table.

## Configuration

The gateway supports the following environment variables:

| Variable | Default | Description |
|---|---|---|
| ISO8583_DB_PATH | Not set | Path to the SQLite database |
| ISO8583_DB_TIMEOUT_MS | 400 | SQLite busy timeout in milliseconds |
| ISO8583_UPSTREAM_TIMEOUT_MS | 1500 | Upstream connection and correlated request timeout in milliseconds |

Both timeout settings accept positive integer values up to 60,000 milliseconds. Invalid values fall back to their defaults.

## Running the Gateway

```bash
export ISO8583_DB_PATH=./gateway.sqlite
export ISO8583_DB_TIMEOUT_MS=400
export ISO8583_UPSTREAM_TIMEOUT_MS=1500

./build/gateway 127.0.0.1:8500 127.0.0.1:8501
```

- Listening endpoint: 127.0.0.1:8500
- Upstream authorizer endpoint: 127.0.0.1:8501

The upstream authorizer must be available to process eligible transactions.

## Transaction Persistence

Transactions are correlated using STAN, RRN, transaction date and operation type.

The supported transaction statuses are:

- **PENDING:** Forwarded transaction awaiting an outcome.
- **APPROVED:** Transaction approved by the upstream authorizer.
- **DECLINED:** Transaction rejected locally or declined by the upstream authorizer.

An upstream timeout does not automatically indicate a declined transaction. Unresolved transactions remain PENDING.

Sensitive information such as complete PANs, PIN blocks and raw ISO 8583 messages is not persisted.

## Automated Testing

Run all public Day 5 tests:

```bash
python3 tests/test_day05_gateway.py --gateway ./build/gateway
```

Run an individual test:

```bash
python3 tests/test_day05_gateway.py --gateway ./build/gateway --case allowed
```

### Public Test Results

| Test | Result |
|---|---|
| Allowed transaction | PASS |
| Amount limit | PASS |
| Luhn validation | PASS |
| Merchant validation | PASS |
| Fragmented TCP frames | PASS |
| Policy precedence | PASS |
| Missing required field | PASS |
| Invalid bitmap | PASS |

All eight public tests passed.

## Diagnostics

The gateway uses a monotonic clock to measure transaction processing latency.

Diagnostic output examples:

```text
[gateway] Outcome=LOCAL_REJECT DE39=61 Latency_ms=1
[gateway] Outcome=UPSTREAM_RESPONSE DE39=05 Latency_ms=12
[gateway] Authorizer response timeout
```

Latency values are illustrative and vary depending on execution conditions.

## Known Limitations

- Upstream response deadlines require sufficient message correlation fields.
- Standalone stalled writes do not have independent deadlines.
- Outgoing queues are limited to 128 frames per destination. Exceeding this limit closes the affected session.
- Additional timeout, database failure and concurrent-client acceptance tests have not been independently verified.
