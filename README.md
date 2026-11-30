# Week 10, Day 2: TCP Gateway Skeleton

## Student files

- `Day_02_TCP_Gateway_Student_Worksheet.pdf` - requirements, questions, and rubric.
- `logger.hpp` - optional C++17 thread-safe logging helper.
- `public/test_gateway.py` - public black-box networking tests.

Compile a gateway executable that accepts exactly these two IPv4 endpoints:

```sh
./gateway 0.0.0.0:8500 127.0.0.1:8600
```

The automated test runner allocates fresh ports and starts its own mock authorizer.
Run it from the directory containing the gateway executable:

```sh
python3 public/test_gateway.py --gateway-cmd './gateway {listen} {authorizer}'
```

The placeholders are literal and the runner replaces them with test endpoints.
No external Python packages are needed. It requires Python 3.9 or newer.

### Submission

Submit a **Git repository URL**, not a ZIP or a binary. Any Git host is accepted,
provided the instructor can clone the repository. Include all source files,
build configuration, and a README explaining dependencies, reproducible build
steps, executable location, invocation, architecture, answers to the five
questions, and public-test results. The instructor will clone, build, and run
both suites. A clean-clone build is part of the evaluation.

The mock authorizer understands two-byte big-endian framing for testing. Its
synthetic message bodies have an ISO 8583-style MTI and bitmap but are not
validated as genuine ISO 8583 messages. The gateway is required to relay the
bytes transparently, so it does not need to understand the framing.

The public tests do not replace integration with the course's Python ISO 8583
simulator. Run an additional real simulator client-to-authorizer scenario
through the gateway once its endpoints are configured.
