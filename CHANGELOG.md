# Changelog

Format: [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
versioning: [Semantic Versioning](https://semver.org/).

## [Unreleased]

### Added
- Analytic performance/size optimization knobs (no behavior change by default):
  - `W5500_READ16_STABLE_SINGLE`: `w5500_read16_consistent()` reads a 16-bit
    register once instead of double-sampling (only for known-stable
    registers; measured SPI transactions per call drop from 2 to 1).
  - `W5500_POLL_MAX_EVENTS`: `w5500_poll()` event-buffer capacity override.
  - `W5500_MQTT_PKT_MAX`: MQTT packet buffer size override;
    `W5500_MQTT_TX_MAX` / `W5500_MQTT_RX_MAX` override the two buffers
    independently (both default to `W5500_MQTT_PKT_MAX`).
  - `W5500_NO_STATS`: compile out the `stats` pointer and all counter
    increments (context 256 -> 248 B on 64-bit); `w5500_set_stats` becomes a
    no-op, `w5500_get_stats` returns NULL.
  - `W5500_STORAGE(name, bytes)`: aligned caller storage for every module.
    All `*_init()` (DHCP, DNS, SNTP, Modbus server/client, MQTT) reject
    misaligned `mem` with `W5500_ERR_PARAM`; `W5500_CONTEXT_STORAGE` is built on it.
  - `W5500_DNS_NO_CACHE`: compile out the four-entry DNS answer cache
    (`w5500_dns_size()` 1520 -> 832 B on 64-bit); `w5500_dns_set_cache`
    and `w5500_dns_cache_clear` become no-ops.
  - DNS resolver uses one packet buffer for query and reply (retries rebuild
    the query first): `w5500_dns_size()` 1912 -> 1520 B on 64-bit (1400 B
    before the cache expansion below).
  - DHCP client uses one packet buffer for request and reply (retries rebuild
    the request first): `w5500_dhcp_size()` 1240 -> 664 B on 64-bit.
  - SNTP client uses one packet buffer; the fixed request is rebuilt per
    send: `w5500_sntp_size()` 144 -> 96 B on 64-bit.
  - `w5500_modbus_server_size_for(max_clients)`: server storage is sized to
    the configured listener count (320 B for 1, 1160 B for 4 on 64-bit);
    `w5500_modbus_server_init` checks only the required bytes, and
    `w5500_modbus_server_size()` stays the size for four.
  - Modbus client uses one packet buffer for request and reply; a resend
    rebuilds the request and discards any partial reply:
    `w5500_modbus_client_size()` 832 -> 576 B on 64-bit.
  - `w5500_poll()` reads common `IR`/`IMR`/`SIR` in one burst, saving one SPI
    transaction per poll.
  - DNS cache retains all A records and per-record TTLs for multi-answer hits;
    `w5500_dns_size()` is 1520 B with cache or 832 B with
    `W5500_DNS_NO_CACHE` on 64-bit. Cache deadlines now handle uint32_t clock
    wrap; cached durations cap below half the clock range.
  - `W5500_POLL_MAX_EVENTS` must be 1..255; other values fail at compile time.
- `make size`: size-oriented core build (`-Os`, `-ffunction-sections`,
  `-fdata-sections`, `W5500_MINIMAL`, `ar`, `size`);
  hints `-Wl,--gc-sections`, `-Os`, `-flto`. Also prints per-module
  `size` of the full build and the top 12 stack users (`-fstack-usage`).
- `make configs` and a CI `configs` job: the unit-test suite under
  `W5500_NO_STATS`, `W5500_DNS_NO_CACHE`, `W5500_READ16_STABLE_SINGLE` and all
  three together (with `W5500_MQTT_PKT_MAX=256`), plus a core-only
  `W5500_MINIMAL=1` library build. Tests that a knob changes are skipped or
  use the knob's expected SPI count.
- `tests/test_perf.c` (host): locks current SPI-transaction baselines
  (`w5500_check`=3, `w5500_socket_tx_free`=2, `w5500_socket_rx_available`=2,
  idle TCP `w5500_poll`=3) via `w5500_stats_t`, no hardware.
- CMake build (`CMakeLists.txt`) with CTest registration for the eight unit
  tests and two host demos, `W5500_MINIMAL` and host-target options, plus a
  CMake job in CI.
- Optional diagnostics counters (`w5500_stats_t`): caller-owned, attached with
  `w5500_set_stats()`; tracks SPI frames/bytes, timeouts, link changes,
  socket opens/closes and sent/received bytes and datagrams. Disabled by
  default, so the fast path has only a NULL check.
- HTTP codec promoted to the core layer (`w5500_http.h`, `w5500_http.c`) with
  `w5500_` prefixed API, a `fuzz-http` harness, and the STM32/host examples
  linked against the core source.
- DNS resolver upgrades: CNAME chain following, up to four A records per
  answer with TTL (`w5500_dns_init_multi()`), and an opt-in four-entry answer
  cache (`w5500_dns_set_cache()`, `w5500_dns_cache_clear()`). The legacy
  callback API and default (no cache) behaviour are unchanged.
- MQTT 3.1.1 client (`w5500_mqtt.h`): QoS 0 publish and QoS 0/1 subscribe over
  one TCP socket, caller-owned storage, tick-driven poll, keepalive PINGREQ; the
  caller reconnects with `w5500_mqtt_connect()` after a disconnect event.
  Codec and state-machine fuzzing (`fuzz-mqtt`, `fuzz-mqtt-state`).
- Basic HTTP examples: shared codec (`w5500_http.h`), STM32 HTTP client
  (DHCP -> DNS -> GET -> parsed status/headers/body), STM32 HTTP server
  (port 80, 200/404), host demo in CI, `tests/test_http.c`.
- Stronger tests: unstable FSR/RSR counter (read16_consistent timeout), UDP
  header error paths (truncated/inconsistent), partial datagrams, two-step
  DHCP renew (unicast + NAK), Modbus callback exception 04, SNTP LI=3.
  `fuzz-send-recv` now fuzzes the unstable-counter knob.
- SNTP client (`w5500_sntp.h`): mode-3 request, Unix time, 3 attempts 2 s
  apart, `fuzz-sntp` harness.
- IGMPv2 for UDP multicast: `W5500_SOCK_F_IGMP_V2` flag (Sn_MR.MC, requires
  `W5500_SOCK_F_MULTI`).
- `w5500_set_socket_buffers_ex()` - independent TX/RX layouts per socket.
- Nightly `Nightly fuzz` workflow: `FUZZ_TIME=300`, corpus and crash
  artifact uploads.
- Modbus TCP (`w5500_modbus.h`): server for FC 3/4/6/16 with up to 4 clients
  and a callback-based register map, plus a polling client; `fuzz-modbus`;
  `examples/stm32f4_modbus_server`; `make examples` in CI.
- Documentation set: `docs/architecture.md`, `docs/api.md`,
  `docs/protocols.md`, `examples/README.md`, `ports/README.md`,
  `CONTRIBUTING.md`.
- `examples/host_mock_demo`: the full DHCP -> DNS -> TCP flow executed
  against the emulator; `make examples` now builds and runs it in CI.
- `examples/stm32f4_bench` plus `w5500_port_stm32_cycles()`: cycle-count
  measurements for check, send staging and idle polling.
- CI: gcc and clang matrix for `make test`/`make examples`, plus a gcov
  coverage artifact.

### Changed
- DNS parser compares wire-format names directly and tracks CNAME targets by
  offset instead of decoding names into stack buffers: `-Os` stack use of
  `w5500_dns_parse_response_ex()` drops from 656 to 192 B.
- Modbus server reads one ADU at a time and reuses one buffer for request and
  reply (no memmove between frames); server storage drops from 576/2184 B to
  320/1160 B for 1/4 listeners on 64-bit.
- Protocol polls only read a socket after `w5500_poll()` has delivered its
  `DATA_RECEIVED` event, avoiding idle `Sn_RX_RSR` reads; call `w5500_poll()`
  before the protocol polls each iteration. UDP `sendto()` is all-or-nothing
  (no partial datagrams).
- `w5500_poll()` skips the PHYCFGR read when there is no link callback and no
  stats block attached; `w5500_irq_pending()` reads IR/IMR/SIR in one burst.
  DHCP no longer reads `Sn_TX_FSR` twice per transmit; MQTT parses inbound
  packets with a cursor instead of shifting the buffer per packet.
- STM32 `spi_transfer_burst` queues the next TX byte while the current one
  shifts out; DNS/DHCP packet builders clear only the fixed header instead of
  the whole packet buffer.
- **No dynamic memory at all**: `malloc/free` removed; the heap 2-argument
  `w5500_init(handle, plat)` is gone; `w5500_init(handle, mem, size, plat)`
  (caller storage) is the only constructor. `W5500_CONTEXT_SIZE`,
  `W5500_CONTEXT_STORAGE`, `w5500_context_size()`. `W5500_CONTEXT_STORAGE` is C99 aligned; `W5500_CONTEXT_ALIGN`; `w5500_init` rejects misaligned storage (`W5500_ERR_PARAM`).
- UDP sockets no longer read `Sn_SR` during `w5500_poll()`: UDP has no
  passive close, so one SPI read per socket per poll is saved.

### Fixed
- `w5500_mqtt_build_connect()` / `w5500_mqtt_connect()` reject a password
  without a user name (previously a malformed CONNECT could overrun the
  declared remaining length). MQTT parsing now requires exact CONNACK and
  PUBACK/UNSUBACK lengths and non-zero packet identifiers.
- `w5500_socket_open[_ex]()` with `local_port == 0` now assigns a software
  ephemeral source port 49152..65535, avoiding ports of open sockets; MQTT
  and the Modbus client use it instead of writing port 0 or a fixed 0x3000.
- HTTP request-line parsing requires an `HTTP/1.0` or `HTTP/1.1` version
  byte and a line terminator after it.
- DNS and SNTP now treat an unsent UDP datagram (no TX-buffer room) as
  `W5500_ERR_BUSY`: the start call leaves the request active for an immediate
  poll retry, and retries do not advance their timer or burn an attempt. A
  hard start error closes the socket and returns to idle.
- Modbus server failed listener reopens back off for eight server `poll()`
  calls instead of retrying a blocking open/listen on every poll. DNS cache
  documentation now states the 127-byte name limit.
- `w5500_socket_set_keepalive()` wrote the 8-bit `Sn_KPALVTR` register with a
  16-bit write, leaving keepalive at 0 and touching the adjacent address;
  values above 255 are now rejected and the register is written as one byte.
- DHCP, DNS and SNTP socket callbacks now consume `DATA_RECEIVED` events and
  handle `DISCONNECTED`/`ERROR`, clearing the module's socket pointer and
  finishing the pending request instead of keeping a stale handle.
- DNS cache updates replace an existing entry for the same name instead of
  rounding through duplicate slots, so a stale older answer cannot win.
- Modbus client no longer fails with `ERR_STATE` before parsing when a stale
  tail fills the shared receive buffer; it parses/trims first.
- DNS: restarting a query drops a pending cache hit from the previous start;
  before, the old answer was delivered for the new name.
- Modbus client: after a resend, a late tail of the previous reply no longer
  corrupts the new reply frame; resend reports send errors instead of
  ignoring them.
- UDP `recvfrom()` reports the datagram source on every chunk and no longer
  overwrites it with the TCP `Sn_DIPR`/`Sn_DPORT` latch.
- MQTT `w5500_mqtt_parse()` rejects a NULL `consumed` pointer.
- UDP partial-read state resets when the chip loses the unread datagram tail.
- `w5500_http_header_value()` returns NULL for a NULL header buffer or name.
- `w5500_set_stats(NULL, ...)` returns `W5500_ERR_PARAM` in every build,
  including `W5500_NO_STATS`.
- `W5500_MQTT_PKT_MAX` must be 2..65535; other values fail at compile time.
- MQTT: reassemble fragmented inbound frames, reject oversized frames with
  ERROR, guard callback reentrancy, acknowledge inbound QoS 1 with PUBACK,
  and reject invalid fixed-header flags/QoS 3. A `poll()` before TCP
  connect completes no longer tears down the session.
- DHCP: a busy SEND or short TX buffer defers retransmission instead of
  consuming attempts or sending a truncated packet; expired/NAK leases are
  cleared from the chip and `get_config()`; large clock jumps go straight to
  DISCOVER; zero server ids and mismatched renew ACKs are ignored.
- HTTP: builders reject NULL inputs and invalid status codes; response
  status requires HTTP/1.0|1.1 and exactly three digits; request method/path
  longer than 255 bytes are rejected.
- MQTT: outbound packets reset the keepalive timer; refused SUBACK emits
  ERROR; invalid SUBSCRIBE does not consume a packet id; clean-session
  CONNACK with session-present is rejected.
- HTTP: `body_len` is capped at `Content-Length`; header lookup is
  case-insensitive with OWS trimming; `Transfer-Encoding` responses are
  rejected; empty reason phrases are accepted; `reason_len` is 16-bit.
- `w5500_socket_close()` no longer leaks a socket slot when the chip does not
  accept the CLOSE command (timeout); the slot is always released, so all four
  sockets stay available.
- SNTP replies whose transmit timestamp converts to Unix time 0 are now
  rejected instead of completing the request with an epoch callback.
- Data followed by a peer FIN is no longer lost: the driver keeps the socket
  alive, delivers `DATA_RECEIVED`, and reports `DISCONNECTED` only after the
  RX buffer is drained.
- A lost `SEND_OK` interrupt can no longer wedge a socket in `ERR_BUSY`: the
  TX read/write counters are used to finish the send and emit `SEND_DONE`.
- A fatal `TIMEOUT` no longer emits a stale `DATA_RECEIVED` for data that is
  being discarded; the error event is the only event for that socket.
- `open_ex`: Sn_MR option flags (ND/MULTI/BCASTB/MC) no longer leak into the
  software protocol tag, which made `connect/send/listen` on a flagged socket
  return `W5500_ERR_STATE` by mistake.
- The Modbus client parses replies with a dedicated parser
  (`mb_parse_response`): a reply has a different MBAP layout than a request.

## [0.5.0] - 2026-11-15

### Added
- Core: `w5500_irq_pending()` and SIR-based polling - `w5500_poll()` reads
  only sockets whose SIR summary bit is set.
- Link events: `w5500_get_link_info()` (LNK/SPD/DPX) and
  `w5500_set_link_cb()`; PHYCFGR is sampled when no other interrupt is
  pending.
- `w5500_check()` also verifies the factory RTR value;
  `w5500_set_ping_block()`.
- `w5500_socket_open_ex()` with no-delay/multicast/broadcast-block flags;
  TTL/TOS, MSS, socket status, manual keep-alive probe (SEND_KEEP).
- `W5500_ERR_BUSY`: one SEND in flight per socket.
- `w5500_set_retransmit()`/`w5500_get_retransmit()` (RTR/RCR).
- Optional `delay_us` platform hook - 100 us steps while waiting for Sn_CR;
  DWT implementation in the STM32 port.
- `w5500_set_socket_buffers()` - per-socket buffer layout.
- DHCP client (`w5500_dhcp.h`) and DNS resolver (`w5500_dns.h`) as a
  separate layer: no heap, tick driven, over a regular UDP socket.
- `examples/stm32f4_dhcp_dns`: DHCP -> DNS -> TCP without an OS.

### Changed
- `send`/`sendto` error precedence: `STATE` -> `PARAM` -> `BUSY`.

### Fixed
- `fuzz-reg-access`: round-trip expectations account for socket register
  aliasing (`off % 0x30`), found by CI.
- `mock_w5500`: SIR is computed as the OR of per-socket `Sn_IR` (as on real
  silicon).
- `send(NULL, ...)` on a busy socket returns `PARAM`, not `BUSY`.

### Fuzzing
- 9 harnesses: `fuzz-dhcp` and `fuzz-dns` added, plus seeds for a DHCP
  offer, a DNS answer and the error-precedence regression.

## [0.4.0] - Stage 2

### Added
- Fuzzing: 7 libFuzzer harnesses, corpus, dictionary, ASan/UBSan modes,
  CI (host-tests + fuzz).

## [0.3.0] - Stage 1

### Added
- Asynchronous W5500 core in C99: global-free context, zero-copy,
  non-blocking sockets with events, STM32 (bare-metal CMSIS) and FreeRTOS
  ports, unit tests against a chip emulator.
