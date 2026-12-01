# TCP Gateway — ISO 8583

## Assignment questions

### 1. Why can one recv() return only part of an ISO 8583 message?

TCP is a byte-stream protocol and does not preserve application message boundaries. A recv() call returns the bytes currently available, up to the supplied buffer size. An ISO 8583 message can therefore arrive across multiple reads, or a single read can contain bytes from multiple messages. The gateway forwards the actual number of bytes received without assuming that a read contains a complete message.

### 2. What is the difference between the listening socket and an accepted socket?

The listening socket waits for incoming connection requests on a specific address and port. When accept() succeeds, it returns a new connected socket used to communicate with that particular client. The listening socket remains available to accept other connections.

### 3. Why does a successful send() not always mean that all requested bytes were sent?

The operating system may accept fewer bytes than requested, for example because of available socket buffer capacity or an interruption after partial progress. The return value indicates how many bytes were accepted. The gateway uses send_all() to track this count and continue sending the remaining bytes until the complete buffer has been accepted or an error occurs. This does not guarantee that the receiving application has processed the data.

### 4. How can the gateway serve several long-lived client connections concurrently?

The main thread accepts incoming connections and creates an independent worker thread for each client. Each worker manages its own client and authorizer sockets and uses poll() to monitor both directions. This allows multiple sessions to remain active without waiting for another client's session to finish.

### 5. When one authorizer connection fails, what should happen to the other active clients?

Only the session associated with the failed authorizer connection should terminate. Its worker closes both connected sockets and releases its resources. Other clients should continue communicating through their own independent sessions, and the main thread should continue accepting new connections.

## Project overview

This project implements a multithreaded TCP gateway in C++17 using POSIX sockets. Its purpose is to act as an intermediary between clients and an ISO 8583 authorizer, forwarding data in both directions without modifying its contents.

The gateway supports multiple concurrent clients, persistent TCP connections, partial reads and writes, binary data forwarding, and independent session cleanup. It does not parse ISO 8583 messages or interpret their framing.

## Dependencies

- Linux or Windows with WSL2 and a Linux environment.
- GCC/G++ with C++17 support.
- POSIX sockets and thread support.
- CMake 3.10 or later (for the supplied build configuration).
- Python 3 and the supplied course test harness (for public testing).
- Git (for cloning the repository).
- Docker (when using the course development environment).

No additional third-party C++ libraries are required by the gateway.

## Development environment

The project was developed using the course Docker image in a persistent WSL2 workspace. To reproduce the course environment, run the following from a Linux or WSL terminal with Docker available:

```bash
docker pull ghcr.io/elidiomenezes/iso8583-course:simulator
mkdir -p ~/iso8583_wk10
cd ~/iso8583_wk10
docker run -dit --name iso8583-dev \
  -v "$PWD:/workspace" -w /workspace \
  -p 8500-8599:8500-8599 \
  ghcr.io/elidiomenezes/iso8583-course:simulator \
  /bin/bash
```

If the container already exists, use `docker start iso8583-dev` instead of creating another container. Ensure its workspace mount points to the intended host directory.

Enter the container:

```bash
docker exec -it iso8583-dev /bin/bash
```

Alternatively, use VS Code with the WSL and Dev Containers extensions, attach to `iso8583-dev`, and open `/workspace`.

Verify the course environment:

```bash
g++ --version
cmake --version
python3 --version
git --version
/root/smoke-test.sh
```

The expected smoke-test result is `COMPLETE ENVIRONMENT AND SIMULATOR SMOKE TEST PASSED`.

## Clone and build

From the container terminal (or a compatible Linux environment):

```bash
cd /workspace
git clone https://github.com/DiegoVargas0813/iso8583.git
cd iso8583
cmake -S . -B build
cmake --build build
```

The resulting executable is `build/gateway`. The commands assume the gateway source and CMakeLists.txt are located at the repository root as documented below. On a native Linux environment, use any suitable workspace instead of `/workspace`.

Alternatively, compile directly from the repository root:

```bash
g++ -std=c++17 -Wall -Wextra -pthread src/main.cpp -o gateway
```

The direct compilation produces `./gateway`.

## Usage

For the CMake build:

```bash
./build/gateway 0.0.0.0:8500 127.0.0.1:8600
```

For the direct build, use `./gateway` instead.

The first argument specifies the listening IPv4 address and port. The second specifies the authorizer IPv4 address and port. Both use the `x.x.x.x:port` format. Invalid arguments are rejected with an error message.

In this example, the gateway listens on port 8500 on all IPv4 interfaces and connects to an authorizer on port 8600 in the same network namespace. Run the simulator and gateway inside the same container when using these loopback addresses.

## Architecture

The gateway uses a thread-per-session architecture with blocking TCP sockets and `poll()` for bidirectional I/O.

```text
                     Gateway process
                +------------------------+
                | Main thread            |
                | Listening socket       |
                | accept()               |
                +-----------+------------+
                            |
                 Creates one worker per client
                            |
Client A <----> [Client socket | Worker A | Authorizer socket] <----> Authorizer
Client B <----> [Client socket | Worker B | Authorizer socket] <----> Authorizer
```

The main thread owns the listening socket and accepts incoming connections. Each accepted client is assigned an independent worker thread. The worker owns the accepted client socket and establishes a dedicated outgoing authorizer socket.

Each worker uses `poll()` to monitor both sockets, `recv()` to read available bytes, and `send_all()` to forward the received bytes to the opposite socket. The worker continues forwarding until a connection closes or an unrecoverable error occurs. Both connected sockets are then closed.

Because sessions do not share authorizer connections, the gateway does not need transaction correlation or ISO 8583 message parsing. The main thread remains available to accept new clients while existing workers wait for or forward data.

### Main functions

| Function | Responsibility |
| --- | --- |
| `main()` | Validates arguments, creates the listening socket, accepts clients, and starts workers. |
| `parse_address()` | Validates and converts IPv4 address and port arguments into socket address structures. |
| `handle_session()` | Manages an individual session, establishes the authorizer connection, and closes owned sockets when the session ends. |
| `connect_authorizer()` | Creates and connects a dedicated outgoing TCP socket. |
| `relay_data()` | Monitors both sockets and forwards bytes in either direction. |
| `send_all()` | Repeats send operations until all supplied bytes are accepted by the destination socket or an error occurs. |
| `log_message()`, `log_error()`, `log_system_error()` | Report application activity and errors using synchronized console logging. |

### Error handling and limitations

The gateway handles interrupted reads, writes and polling, partial writes, connection failures, disconnections, and worker creation failures. `MSG_NOSIGNAL` prevents a broken connection during `send()` from terminating the process with SIGPIPE. Errors in a session cause that session to close without intentionally disconnecting other clients.

The implementation uses detached worker threads and blocking sockets. A slow destination can block its own worker. The relay closes the session when either side reaches EOF rather than implementing independent TCP half-close handling. Coordinated graceful shutdown is not implemented.

## Testing

### Public tests

From the repository root, run the supplied harness against the CMake build:

```bash
python3 public/test_gateway.py --gateway-cmd './build/gateway {listen} {authorizer}'
```

For the direct build, use the command that was used for the recorded test run:

```bash
python3 public/test_gateway.py --gateway-cmd './gateway {listen} {authorizer}'
```
### Course simulator integration

Status: **Pending execution.**

Start the course authorizer on port 8600, start the gateway listening on port 8500 with the authorizer as its destination, and configure the simulator client to connect to port 8500. Use compatible framing on the client and authorizer. Send a request and verify that the response is received through the gateway.

Record the exact simulator commands, framing, request MTI, response MTI, DE39, and observed result here after execution. The public test results do not establish that this separate integration test has passed.


## Repository layout

```text
iso8583/
├── src/
│   └── main.cpp
├── public/
│   └── test_gateway.py
├── CMakeLists.txt
├── .gitignore
└── README.md
```

Generated executables and build directories are excluded from version control. The project is submitted as a Git repository so that it can be cloned and built from source.
