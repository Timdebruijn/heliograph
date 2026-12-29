# Architecture

## Layering

```
┌──────────────────────────────────────────────────────────────┐
│ Physical            RS485 (MVP) │ RS232 │ CAN │ TCP (later)  │
└───────────────────────────────┬──────────────────────────────┘
                                │
┌───────────────────────────────▼──────────────────────────────┐
│ Transport      Transport (abstract)                          │
│                Rs485Transport   (host tests: MockTransport)  │
│                UART-config, framing help, timeouts, bus lock │
└───────────────────────────────┬──────────────────────────────┘
                                │  bytes in/out — no protocol knowledge
┌───────────────────────────────▼──────────────────────────────┐
│ Driver         InverterDriver (abstract)                     │
│                EversolarDriver  ModbusProfileDriver          │
│                SunspecDriver    SolaxDriver  SolarmaxDriver  │
│                MockDriver                                    │
└───────────────────────────────┬──────────────────────────────┘
                                │  writes only after a fully valid poll
┌───────────────────────────────▼──────────────────────────────┐
│ State          DeviceContext → DeviceState (immutable snap)  │
│                StateStore (thread-safe), DeviceManager       │
└───────────────────────────────┬──────────────────────────────┘
                                │  reads snapshots — read-only
┌───────────────────────────────▼──────────────────────────────┐
│ Outputs        MQTT │ Modbus TCP │ REST │ Web │ Prometheus   │
└──────────────────────────────────────────────────────────────┘
```

The hard rule: **brand-specific knowledge exists exclusively in `src/drivers/<driver>/`.**
No output module knows the word "EverSolar", except in one place: the string in
`DeviceIdentity::manufacturer`, which comes from the driver and is passed through as data.

This is mechanically enforceable, and `tools/check_layering.sh` is what enforces it — rules 1
and 2:

```
1. Brand names do not appear outside src/drivers/  — not even in comments
2. The host-testable core does not include any Arduino/ESP-IDF headers
```

The script has since grown past those two, one rule per class of mistake that reached the tree
unnoticed. **Run it for the list**; it prints every rule by name. This page deliberately does not
repeat them, because a copy of a list is a copy that goes stale — this block itself stopped at
three while the script was at nine.

**This check must be run in full.** Its last line is `RESULT: PASS` or
`RESULT: FAIL`. Earlier versions ended with the "OK" of the final sub-check, so that
`check_layering.sh | tail -1` reported success while an earlier check had failed — that is
exactly what happened during Phase 7, and it hid a real violation for an entire phase.

Rule 1 deliberately also applies to comments. The moment the canonical model starts explaining
itself in terms of one driver ("the EverSolar doesn't have this field"), the rule dilutes into
"ah, it's just a comment" and becomes unenforceable. `errorCodeSupported` therefore documents
*why* the flag exists, not which inverter needed it.

## Data flow and task model

```
        ┌──────────────┐   uart1 (excl.)   ┌──────────────┐
        │ rs485Task    │ ◄───── mutex ────►│  RS485 bus   │
        │ core 1 pr 5  │                   └──────────────┘
        │ 8192 B       │
        └──────┬───────┘
               │ publish(snapshot)   ← only writer
        ┌──────▼───────┐
        │  StateStore  │  shared_ptr<const DeviceState>, mutex
        └──────┬───────┘
               │ snapshot()          ← only readers
     ┌─────────┼─────────┬─────────────┬────────────┐
     ▼         ▼         ▼             ▼            ▼
  rs485Task async_tcp async_tcp    loopTask     async_tcp
  (MQTT     (REST)    (web/SSE)    core 1       (Modbus TCP,
  publish*) any core  any core     pr 1         eModbus)
            pr 10     pr 10                     any core, pr 10
```

\* MQTT publishing runs on `rs485Task` itself: `MqttOutput::loop()` builds the payloads and
`publish()` only enqueues into espMqttClient's outbox. The library's own `mqttclient` task
drives the socket. See "MQTT task model" below.

### Tasks

| Task | Core | Prio | Stack | Responsible for | WDT |
|---|---|---|---|---|---|
| `rs485Task` | 1 | 5 | 8192 | UART1, active driver, poll cycle, discovery, and pushing snapshots to the outputs (`MqttOutput::loop()`, Modbus refresh, SSE notify). 8192 since the stack-canary crash of 2026-07-19 (TRACE path through newlib vsnprintf); see main.cpp | ✔ |
| `mqttclient` (library) | 1 | 1 | 5120 | espMqttClient's internal task: socket TX/RX, keepalive, draining the outbox, and running the `onMessage`/`onDisconnect` callbacks | ✖ |
| `loopTask` (Arduino) | 1 | 1 | 8192 | Wifi supervision, mDNS, diagnostics, relay safety | ✔ |
| `async_tcp` (library) | any (unpinned) | 10 | 16384 | REST, web, SSE, and the Modbus TCP server: eModbus's `ModbusServerTCPasync` has no task of its own and runs in AsyncTCP's callbacks. AsyncTCP's defaults, never overridden | ✔ (registers itself) |

Two of our own tasks, two library tasks. Deliberately minimal.

Rationale for the core split: wifi/lwIP runs on core 0 by default. By pinning `rs485Task` to
core 1 **at priority 5**, network load cannot disturb RS485 timing — exactly the acceptance
criterion "Modbus client errors do not interrupt inverter polling". The one exception is
`async_tcp`: it is not pinned and runs at priority 10, so it can preempt `rs485Task` on core 1.
docs/audit-2026-07-29.md §F1 measured that on two board variants, found no effect on polling, and
kept the default. The `mqttclient` task also lives on core 1 (the library's default constructor
pins it there at priority 1), but it cannot
preempt the higher-priority `rs485Task`; the MQTT payload building that runs on `rs485Task`
itself is microseconds of pure CPU against a protocol with second-scale timeouts.

Watchdog: `esp_task_wdt` with a 120 s timeout (an extended discovery scan legitimately runs
many back-to-back 3 s transactions between feeds — since the address sweep it is fed **per
probe** rather than once per cycle, because a full sweep is dozens of them inside one
iteration); `rs485Task` and `loopTask` register with it, and so does `async_tcp`: AsyncTCP
defaults `CONFIG_ASYNC_TCP_USE_WDT` to 1 and adds its own task (see the watchdog note in
`setup()`). The other library tasks do not. `rs485Task` calls `esp_task_wdt_reset()` every
cycle, even when the poll fails — an unreachable inverter must never cause a reset.

Known trade-off: during an OTA upload, every flash write briefly disables the flash cache,
which stalls any task executing code from flash — on both cores, core pinning does not help.
`rs485Task` can therefore miss UART timing mid-upload and lose a poll or two. Accepted:
uploads are rare, take seconds, and a missed poll is one `consecutiveFailures` tick that the
next successful poll clears.

### MQTT task model and thread safety

VERIFIED 2026-07-22 against the vendored espMqttClient 1.7.x sources (not the online docs,
which are silent on this): on ESP32 every `publish()`/`subscribe()` takes a FreeRTOS mutex
around the outbox (`EMC_SEMAPHORE_TAKE` in `MqttClient.h`/`.cpp`) and the connection state is
`std::atomic`. Calling `publish()` from a different task than the library's own is therefore
safe by design — the library exists to be used exactly this way: its `mqttclient` task pumps
the socket while the application enqueues from wherever it runs.

The flip side: the `onMessage`/`onDisconnect` callbacks run on the `mqttclient` task, so
anything they touch is cross-task state. `MqttOutput` keeps those callbacks down to atomics
(`relayAckRequested_`, `resyncRequested_`, `lastDisconnectReason_`) and the mutex-guarded
`Diagnostics::setLastError()`; the state owned by `loop()` (throttle, discovery bookkeeping)
is only ever mutated on the task that calls `loop()`.

### Shared resources and locking

| Resource | Owner | Protection |
|---|---|---|
| UART1 | `rs485Task` | `SemaphoreHandle_t busMutex` in `Rs485Transport` |
| `DeviceState` | `StateStore` | mutex + `shared_ptr<const>` snapshot |
| NVS config | `ConfigurationStore` | mutex; writes only from `loopTask` |
| Diagnostics counters | `Diagnostics` | `std::atomic<uint32_t>` |

A snapshot is immutable: readers get a `shared_ptr<const DeviceState>` and can hold onto it as
long as they want without the mutex. The writer builds a new `DeviceState` and swaps the
pointer under the mutex. No copy cost per reader, no tearing.

**Output modules have no path whatsoever to the UART.** They only see `StateStore`.

## Interfaces

### Transport

```cpp
enum class TransportType { Rs485, Rs232, Can, Tcp, Mock };

struct SerialProfile {
    uint32_t      baudRate          = 9600;
    SerialParity  parity            = SerialParity::None;
    uint8_t       dataBits          = 8;
    uint8_t       stopBits          = 1;
    uint32_t      responseTimeoutMs = 1000;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual TransportType type() const = 0;
    virtual bool     configure(const SerialProfile& profile) = 0;
    virtual void     flushInput() = 0;
    virtual size_t   write(const uint8_t* data, size_t len) = 0;
    // Reads up to `len` bytes or until timeout. Frame detection is up to the driver.
    virtual size_t   read(uint8_t* buf, size_t len, uint32_t timeoutMs) = 0;
    virtual bool     lock(uint32_t timeoutMs) = 0;
    virtual void     unlock() = 0;
};
```

The transport layer has **no** knowledge of EverSolar framing. It provides bytes and timeouts.
The driver determines when a frame is complete (for EverSolar: read header → length byte →
read the rest).

`Rs485Transport::configure()` does exactly what the Waveshare demo proves:

```cpp
uart_.begin(profile.baudRate, toArduinoConfig(profile), board::kRs485Rx, board::kRs485Tx);
uart_.setPins(-1, -1, -1, board::kRs485De);         // GPIO21 as RTS
uart_.setMode(UART_MODE_RS485_HALF_DUPLEX);         // UART drives DE/RE itself
```

### InverterDriver

```cpp
class InverterDriver {
public:
    virtual ~InverterDriver() = default;
    virtual const DriverDescriptor& descriptor() const = 0;
    virtual bool                 begin(Transport& transport) = 0;
    virtual ProbeResult          probe() = 0;
    virtual PollResult           poll(DeviceState& state) = 0;
    virtual BusErrorCounts       busErrors() const = 0;
    virtual DeviceIdentity       identity() const = 0;
    virtual InverterCapabilities capabilities() const = 0;
    virtual CommandResult        execute(const InverterCommand& command) = 0;
    // Optional hooks with empty defaults: diagnosticQueries(), runDiagnosticQuery(),
    // takeFaultRecords(), decodeFaultFrame(). See src/drivers/inverter_driver.h.
};
```

Per the project brief. `EversolarDriver::execute()` **always** returns
`CommandResult::Unsupported` — not as a temporary MVP limitation but because control codes
`0x12` WRITE and `0x13` EXECUTE are empty in the reference: there is no known write operation
for this protocol at all.

```cpp
enum class PollResult { Ok, Timeout, ChecksumError, InvalidFrame, NotRegistered, TransportError };
```

`poll()` may **only** touch `state` on `Ok`. On any other outcome the previous state remains
unchanged — this way a half-filled measurement never occurs.

### DriverDescriptor

```cpp
enum class DriverSupportLevel { Experimental, Beta, Stable, Deprecated };

struct DriverDescriptor {
    std::string                id;
    std::string                displayName;
    std::string                manufacturer;
    std::string                protocol;
    std::string                description;
    std::vector<TransportType> supportedTransports;
    std::vector<SerialProfile> recommendedSerialProfiles;
    DriverSupportLevel         supportLevel;
    int                        probePriority;
    bool                       supportsAutoDetection;
    bool                       supportsMultipleDevices;
    bool                       supportsRead;
    bool                       supportsWrite;
};
```

EverSolar:

```cpp
{
  .id = "eversolar_legacy",
  .displayName = "Ever-Solar / Zeversolar (legacy PMU)",
  .manufacturer = "Ever-Solar",
  .protocol = "EverSolar PMU RS485",
  .supportedTransports = { TransportType::Rs485, TransportType::Mock },
  .recommendedSerialProfiles = { { 9600, SerialParity::None, 8, 1, 1000 } },  // only one known
  .supportLevel = DriverSupportLevel::Experimental,   // → Beta after Phase 3, Stable after Phase 9
  .probePriority = 10,
  .supportsAutoDetection = true,
  .supportsMultipleDevices = true,    // protocol supports it
  .supportsRead = true,
  .supportsWrite = false,             // 0x12/0x13 empty in the protocol
}
```

Only **one** serial profile for this driver: 9600 8N1 is hardcoded in the reference. We do not
try other combinations — that would be blind brute-forcing. Drivers whose protocol genuinely
allows more list them, and extended discovery tries each in turn (quick discovery only tries the
first). The same distinction governs bus addresses: a driver names the option that selects
*which* device on the bus it talks to (`addressOptionKey`), and extended discovery sweeps it
over 1–9 and 247 plus the driver's own default. Nothing is inferred — a driver that names no such
option is probed once, and a range the driver does not declare is never tried. See
`docs/rest-api.md`.

The driver's list is not the last word at runtime. `config.serial` stores an optional line
override: off by default, and set by the discovery wizard when a device answers at a profile the
driver does not lead with, since otherwise the next boot would reconfigure the line to the
driver's own first choice and the identified device would go silent. It is applied after every
`begin()` — at boot and again after a discovery run — and it is dropped when the driver is
switched by a request that does not itself carry new line settings. See `docs/rest-api.md`.

### DriverRegistry

```cpp
using DriverFactory = std::function<std::unique_ptr<InverterDriver>(Transport&)>;

class DriverRegistry {
public:
    void registerDriver(const DriverDescriptor& d, DriverFactory factory);
    std::vector<DriverDescriptor> availableDrivers() const;
    std::unique_ptr<InverterDriver> create(const std::string& driverId, Transport& t);
};
```

Registration is compile-time conditional:

```cpp
void registerBuiltinDrivers(DriverRegistry& r) {
#if ENABLE_DRIVER_EVERSOLAR
    r.registerDriver(eversolar::descriptor(), eversolar::factory);
#endif
#if ENABLE_DRIVER_MOCK
    r.registerDriver(mock::descriptor(), mock::factory);
#endif
}
```

Adding a new driver = a folder, a `descriptor.cpp`, an `#if` block, fixtures + tests.
**Zero changes** in MQTT, REST, Modbus, or web.

## Canonical data model

### Measurement

```cpp
struct Measurement {
    std::string     id;            // "ac.power.total"
    std::string     displayName;
    MeasurementType type;
    Unit            unit;
    double          value;
    bool            supported;     // whether the driver supports this field at all
    bool            valid;         // last poll produced a valid value
    bool            stale;         // value is too old
    bool            derived;       // calculated, not measured (e.g. dc.power.total)
    uint64_t        timestampMs;
};
```

`derived` is an addition to the model from the project brief. Reason: with EverSolar,
`dc.power.total` is `VPV × IPV` and not a measurement. Without that flag, a consumer would
suggest a precision that isn't there.

The three flags are strictly distinct:

| `supported` | `valid` | `stale` | Meaning |
|---|---|---|---|
| false | — | — | Driver never provides this field → **do not publish** |
| true | false | — | Supported, but never yet read validly → NaN/null |
| true | true | true | Value known but outdated → publish with the stale flag |
| true | true | false | Current measurement |

### Measurement IDs filled by the EverSolar driver

| ID | Source |
|---|---|
| `ac.power.total` | `PAC` |
| `ac.phase_l1.voltage` | `VAC` |
| `ac.phase_l1.current` | `IAC` |
| `ac.phase_l2.*`, `ac.phase_l3.*` | `VAC`/`IAC` L2 and L3, only on the three-phase payload |
| `ac.frequency` | `FREQUENCY` |
| `dc.mppt_1.voltage` | `VPV` |
| `dc.mppt_1.current` | `IPV` |
| `dc.mppt_1.power` | *derived* |
| `dc.mppt_2.*` | only on payloads that carry a second string |
| `dc.power.total` | *derived* |
| `energy.today` | `E_TODAY` ÷100 |
| `energy.total` | uint32(`HI`,`LO`) ÷10 |
| `inverter.temperature` | `TEMP`, **signed** |
| `inverter.operating_hours` | `HOURS_UP` |

Not filled (`supported = false`): `ac.phase_l2/l3.*` on single- and dual-string payloads,
`battery.*`, `grid.*`, `ac.phase_l1.power`. These **do not** appear in MQTT, not in HA, and
are NaN in Modbus.

### DeviceState

```cpp
struct DeviceState {
    bool     bridgeOnline;
    bool     inverterOnline;
    bool     dataValid;
    bool     dataStale;
    uint64_t lastPollAttemptMs;
    uint64_t lastSuccessfulPollMs;
    uint32_t consecutiveFailures;
    DeviceIdentity        identity;
    InverterCapabilities  capabilities;
    std::vector<Measurement> measurements;
    uint16_t    statusCode;
    uint16_t    errorCode;
    bool        errorCodeSupported;   // EverSolar: false
    std::string statusText;
};
```

### Stale and offline logic

Per the project brief:

| Event | Effect |
|---|---|
| 1 failed poll | Previous data remains valid, `consecutiveFailures = 1` |
| 3 failed polls | `dataStale = true`, values remain visible |
| 10 failed polls (± 100 s) | `inverterOnline = false`, `dataValid = false` |
| Valid poll | Everything recovers, `consecutiveFailures = 0` |

Back-off: 10 s → 20 s → 40 s → 60 s (max) at the default 10 s interval; the ceiling is 60 s or the
configured `polling.interval_seconds`, whichever is larger, so a retry is never faster than a
normal poll. After `inverterOnline = false`, the bridge keeps
trying at that ceiling (60 s by default). **Never** a reboot, never unbounded logging: a
repeated error is logged once at WARN and then counted at DEBUG.

This is exactly the night scenario: the inverter disappears from the bus, the bridge stays
online, MQTT/REST/Modbus keep responding with `inverter_online: false`, and in the morning the
inverter registers itself again on its own.

### DeviceManager

```cpp
using DeviceId = std::string;

class DeviceManager {
public:
    std::vector<DeviceId> devices() const;
    std::shared_ptr<const DeviceState> state(const DeviceId& id) const;
};
```

A bridge polls up to `kMaxDevices` (8) physical devices, and no interface is a singleton.

`DeviceId` prefers the serial number — `"<driverId>-<serialNumber>"`, e.g.
`eversolar_legacy-XH300060115506193600V610` — because that identifies the physical unit however
it happens to be addressed. It falls back to `"<driverId>-<instanceKey>"`, where the instance key
is the Modbus unit id or PMU address the driver was configured with, and only then to the bare
driver id.

The fallback is not cosmetic. `deviceId()` is read once, in `setup()`, to key the state store —
and at that moment **no driver in this build has a serial number**: Growatt never reads one,
EverSolar and SunSpec learn theirs on the first poll or chain walk. Without the instance key,
three identical inverters on one bus all resolved to the bare driver id, `DeviceManager::add`
handed all three the same store (it is idempotent by contract), and they overwrote each other's
readings into one set of entities. REST and MQTT use this id in their paths.

## Capability model

```cpp
enum class InverterCapability { ReadAcPower, /* ... */ SynchronizeTime };

struct NumericCapability {
    bool   supported;
    bool   writable;
    double minimum, maximum, step;
    Unit   unit;
};

struct InverterCapabilities {
    std::bitset<64> read;
    std::bitset<64> write;
    std::map<InverterCommandType, NumericCapability> numeric;
    uint8_t phaseCount;   // EverSolar: 1, or 3 with the three-phase payload
    uint8_t mpptCount;    // EverSolar: 1 or 2, from the payload layout
    bool    hasBattery;   // EverSolar: false
};
```

EverSolar sets: `ReadAcPower, ReadAcVoltage, ReadAcCurrent, ReadGridFrequency, ReadDcVoltage,
ReadDcCurrent, ReadDcPower(derived), ReadEnergyToday, ReadEnergyTotal, ReadTemperature,
ReadOperatingHours, ReadStatus`. `write` is empty. `ReadErrors` is **not** set.

Capabilities are the only gate to the outputs:

```
capabilities.write.none()  →  no HA control entities
                              no writable Modbus registers (FC6/16 → exception)
                              no REST control endpoints
                              no MQTT command topics
```

That is not an `if (driverId == "eversolar")` check but follows from the bitset. A future
Growatt driver sets write bits and the control entities appear automatically — without the
output modules being touched.

## Command model and dispatcher

Fully implemented, including tests. Which drivers decline is in
[security.md § What can reach the inverter](security.md#what-can-reach-the-inverter), which is
the one place that list is maintained.

```
MQTT / REST / Modbus / HA
          │
          ▼
   CommandDispatcher
     1. global read-only mode?           → ReadOnlyMode
     2. control.inverter_writes_enabled? → Rejected
     3. capabilities.write[type]?        → Unsupported
     4. range/step validation            → OutOfRange / Unsupported
     5. rate limit                       → RateLimited
     6. driver->execute(command)         (1 and 2 re-checked just before)
          │
          ▼
       Driver → Unsupported, for most of them (see below)
```

Two drivers do not answer `Unsupported`. `modbus_profile` declares `supportsWrite` and writes
one holding register over FC06. It is dormant because every `[[write]]` row in every shipped
profile is `verified = false`, and a row is served only when its profile also reads the setpoint
back (see [write-path.md](device-profiles/write-path.md#a-read-back-is-required)). `sunspec`
declares it too, implements `execute()` for the power limit (`WMaxLimPct` / `WMaxLim_Ena`) and
connect/disconnect (`Conn`), and needs the inverter to have published SunSpec model 123. Both
serve an unverified control only on a device whose `allow_unverified_writes` option is on, and
only behind `read_only_mode` and `control.inverter_writes_enabled`. Neither has ever written to a device.

The gate that holds for all of them is `security.read_only_mode`, earlier in the chain — with
the exception named above under discovery, which is not a command and does not pass through it.

Two details of that chain are easy to get wrong and are worth stating.

**Gate 3 asks the command, not the driver.** Whether a value is required follows from the
command type (`commandTakesNumericValue`), so a driver that declares a write capability but
publishes no `NumericCapability` is *refused*, not waved through. That check used to live inside
`if (nc.supported && nc.writable)`, which made a missing bound a bypass — the failure mode being
that the first driver to grow a write path gets no range checking at all.

**Gate 4 is not one queue.** Commands that change whether the inverter runs at all — `Start` and
`Stop` — ride a separate track: never blocked by a burst of restricting traffic, but still spaced
so a loop cannot saturate the bus with them. Everything that carries a value uses the normal
burst allowance. The reason is that `RateLimited` is a *drop*, not a defer — nothing queues or
retries — and losing "run" or "stop" is worse than losing "run at 60%", which an automation
resends on its next tick. A limit set to its own maximum is deliberately **not** exempt: deriving
"unrestricted" from a bound the driver may not have thought about reintroduces exactly the trust
gate 3 removes.

The dispatcher locks only its rate-limiter bookkeeping; `execute()` runs outside that lock,
because a real write is a multi-second RS485 transaction and bus exclusivity is already the
transport's job.

```cpp
enum class CommandResult { Ok, Unsupported, Rejected, ReadOnlyMode,
                           OutOfRange, RateLimited, DriverError, Timeout };
```

The dispatcher is host-tested in Phase 4: every command type against a read-only mock must
return `ReadOnlyMode`, and against a write-capable mock with an invalid value, `OutOfRange`.
This makes the gates a testable contract instead of a promise.

## Discovery model

```cpp
struct ProbeResult {
    bool        responded;
    bool        checksumValid;
    int         confidenceScore;     // 0-100
    std::string detectedManufacturer;
    std::string detectedModel;
    std::string serialNumber;
    std::string firmwareVersion;
    std::vector<std::string> evidence;
};
```

### Safe EverSolar probe

The registration procedure happens to be an excellent probe: it is entirely read-only, and the
only thing it "changes" is a volatile bus address that the inverter forgets on power loss.

| Step | Frame | Evidence on success | Score |
|---|---|---|---|
| 1 | `10 04` re-register (broadcast) | — (no response expected) | 0 |
| 2 | `10 00` offline query | Response with valid checksum | +40 |
| 3 | — | Payload is printable ASCII (serial number) | +25 |
| 4 | `10 01` register address | ACK = exact `0x06` | +20 |
| 5 | `11 03` query inverter ID | ASCII identification string | +10 |
| 6 | `11 02` query normal info | Payload decodes as a known layout | +5 |

Maximum 100. A second identical round is mandatory: if the results diverge, the score is
halved.

Automatic selection is only allowed if **all** conditions hold:

- exactly one driver ≥ threshold (default **80**);
- checksum valid;
- two consecutive probes gave the same serial number;
- the second-highest candidate scores ≥ 20 points lower.

Otherwise: show candidates in the web interface, user confirms. In the MVP, de facto only ever
one real driver is registered, so the second condition is trivial — but the logic is tested
with a mock registry containing two competing drivers.

### Forbidden during discovery — and how far that is enforced

Writing, Modbus FC5/6/15/16, broadcast writes, start/stop, power limits, address changes,
setting time, factory reset, firmware update, brute-forcing.

**What is enforced:** the discovery engine calls **exclusively** `driver->probe()`, never
`execute()`. Every command the firmware can issue goes through `execute()`, so none of them is
reachable from a discovery run. That is a property of the call site, and
`test_discovery_never_executes_a_command` holds it in place.

**What is not enforced, and used to be claimed here.** This section previously said `probe()`
receives a `ProbeContext` with a `readOnly` transport wrapper that refuses writes outside a
per-driver whitelist. No such type exists, in `src/` or anywhere else — the sentence described a
design that was never built. A driver's `probe()` holds the same `Transport&` it was handed in
`begin()`, and nothing structurally stops it from writing.

Building the wrapper as described turns out not to be possible at the transport layer: on RS485
every request is a transmission, so a byte-level guard cannot tell a Modbus read from a Modbus
write without protocol knowledge — and protocol knowledge in the transport is what the layering
rule exists to prevent. The distinction is only available one layer up, at
`modbus::writeSingleRegister()` and at the PMU control codes. That remains possible to build; it
is not built.

**And one write during discovery is unavoidable.** The AA55/PMU family registers a device by
assigning it a bus address, so `EversolarDriver::probe()` transmits `kReRegister` and
`kSendAddress` by design. There is no read-only way to discover such an inverter. A guard would
have to permit it explicitly rather than forbid all writes — which is why the whitelist appeared
in the sentence above, and why deleting the sentence is not the same as deleting the idea.

Modes: **Quick** (only drivers with `supportsAutoDetection`, recommended profile, 1 round),
**Extended** (all profiles, multiple rounds — can only be started manually), **Manual**.

There is no scanning across Modbus ID 1..247.

## Mock driver

`mock_inverter` proves the acceptance criterion "the mock driver works without any change to
the outputs".

- Simulates a 3-phase hybrid with 2 MPPTs and a battery — deliberately **different** from
  EverSolar, so it's visible that the outputs assume nothing about EverSolar.
- Generates a day curve (sine based on uptime), so the web interface feels alive.
- Configurable failure modes: `--fail-checksum`, `--timeout`, `--night` for Phase 9.
- Two variants: `mock_readonly` (write bits empty) and `mock_writable` (write bits set) to test
  the dispatcher.
- Runs on `MockTransport`, so also in the `native` host tests.

## Driver-specific settings

A driver must **not** get its own field in `Configuration`. The moment that happens
(`eversolar_layout`), a second driver costs a change in the config struct, the validator, the
serializer, and the web form — exactly the coupling the architecture is meant to prevent.

Instead, the driver declares its own options:

```cpp
struct DriverOption {
    std::string key;            // "layout"
    std::string displayName;
    std::string description;
    std::string defaultValue;
    std::vector<std::string> allowedValues;  // empty = free text
};
// in DriverDescriptor:
std::vector<DriverOption> options;
```

And the configuration carries them along opaquely:

```cpp
struct DriverSettings {
    std::string   id;       // empty = highest probePriority that was compiled in
    DriverOptions options;  // std::map<std::string, std::string>
};
```

`validateDriverOptions(descriptor, values, error)` checks against what the driver declares.
Unknown keys are **rejected**, not ignored: a silently ignored setting is worse than a refused
one, because the user thinks it was applied.

Added benefit: the options are self-describing, so the web interface can render them
generically. A new driver appears with its settings in the UI without a single line of
frontend work.

Also, `driver.id` has **no** brand name as its default. Empty means "the application chooses":
the registry is already sorted by `probePriority`, so `main.cpp` can choose without knowing
*what* it's choosing.

## Project structure

The structure from the project brief is adopted, with three deviations:

| Deviation | Reason |
|---|---|
| No `src/outputs/raw_tcp/`: the raw serial bridge was planned as an interface-only header and never created | Per §31: deferred. Still not implemented, see the security model below |
| `docs/decisions.md` added | Framework/library choices belong recorded |
| `LICENSE-THIRD-PARTY.md` added | MIT obligation for eversolar-monitor + LGPL components |

The separation transport / drivers / state / commands / outputs / network / config /
diagnostics remains exactly as requested.

## Security model (summary)

Elaborated in `docs/security.md`. Core:

| Topic | MVP |
|---|---|
| Global read-only mode | **On** by default; shown inverted as *Allow control* under *Access & safety*. The relay/DRM outputs (`relays.enabled`) and the inverter write path (`control.inverter_writes_enabled`) each have their own switch under it; a bus address change over REST has none, see docs/security.md |
| Modbus TCP server writing | Off; FC6/16 from a TCP client → exception 0x01 (`modbus.write_enabled`, unrelated to inverter writes) |
| Raw TCP bridge | Off (not implemented) |
| REST GET | Unsecured (local network) |
| REST PATCH/POST | HTTP Basic auth required |
| Web configuration | Same auth |
| OTA | Same auth + firmware magic check |
| MQTT | Optional user/pass |
| Secrets | Never in logs/REST/MQTT/web; password fields return `"***"` or are omitted |
| Rate limiting | 1 req/s on `/actions/*`, body limit 4 KB |

Modbus TCP has no encryption, no authentication, and no authorization. This is stated
explicitly in the README and `docs/security.md`: only expose it on a trusted or filtered
network.

## Several devices on one bus

`DeviceManager` holds up to `kMaxDevices` (8) stores, one per device. `setup()` builds one
driver and one `DeviceContext` per configured device — `driver` first, then `additional_devices`
in order — and `rs485Task` polls **one device per loop iteration**, round-robin.

One per iteration rather than a loop over all of them: the watchdog is fed once per iteration,
and a bus of eight silent devices would otherwise spend eight transaction deadlines back to back
before the outputs ran. Each context keeps its own interval and back-off, so a dead inverter
backs off on its own without slowing the others, and the cursor stops a device whose back-off
has just expired from always losing to the one before it in the list.

A device that cannot be created or started is named on the console and skipped; the others still
poll. Two configured devices that resolve to the same id are caught by a `contains()` check before
`add()` — not by `add()` itself, which is idempotent and would hand back the existing store. The
second is skipped with a log line naming both. With the instance key in the id this only happens
when two entries really are configured for the same address.

**Not every protocol supports two devices on one bus.** The Modbus drivers address each unit
explicitly, so several are fine. The PMU drivers (EverSolar, SoLAX) register by *broadcast* --
"any unregistered unit, speak up" -- with no serial in the request, so two instances of the same
PMU driver race the same handshake and which physical unit each ends up owning is undefined.
One PMU device per bus; mixing a PMU driver with Modbus drivers is fine.

**Not every protocol supports two devices on one bus.** The Modbus drivers address each unit
explicitly, so several are fine. The PMU drivers register by *broadcast* -- "any unregistered
unit, speak up" -- with no serial in the request, so two instances of the same PMU driver race
the same handshake and which physical unit each ends up owning is undefined. One PMU device per
bus; mixing a PMU driver with Modbus drivers is fine.

**Every output is device-keyed, and each made its own back-compatibility call.** They are not
the same call, deliberately:

| Output | Device dimension | What happens to device 1 |
|---|---|---|
| REST | `/api/v1/devices/<id>` | unchanged; `/status` still describes it, plus a `devices` array |
| MQTT / HA | topic subtree + `unique_id` prefix | **keeps** the bridge-scoped topics it always had |
| Modbus TCP | one **unit id** per device, `modbus.unit_id + i` | **keeps** `modbus.unit_id`, map unchanged |
| Prometheus | a `device` label on every inverter series | **gets the label too** — a breaking change |

MQTT and Modbus TCP could keep device 1 exactly where it was, so they did: an existing Home
Assistant install keeps its entities and recorder history, and an existing Modbus client keeps
reading unit 1. Prometheus could not do that without leaving one series unlabelled forever, and
`sum by (device)` with a blank label is worse than a one-off dashboard edit. `docs/prometheus.md`
says what to change.

The Modbus mapping is the Unit Identifier doing the job the specification gives it — addressing
a device on a serial sub-network behind a gateway — so a client needs no vendor-specific address
arithmetic and the register map simply repeats at each unit. The run is consecutive and stops
rather than skipping: a client derives device N by adding, so a hole would be inexpressible. The
diagnostics unit still serves device 1's map, whose bridge block is identical at every unit.

`MqttOutput` keeps one `Channel` per device (its own topics, throttle and discovery signature)
and `buildDiscoveryEntities` takes a `uniqueBase` that scopes every `unique_id`, `object_id`,
retained config topic and HA device identifier. Availability, diagnostics and the relay/DRM
topics stay bridge-scoped, because they describe the bridge — as do the Prometheus counters,
which live in one `Diagnostics` for the whole bus.

## Test strategy

`env:native` runs on the host, without an ESP32. The protocol core (`pmu_protocol.cpp`,
`eversolar_parser.cpp`), the measurement model, the register map, and the dispatcher have
**no** Arduino include whatsoever — that is a hard design requirement, not a side effect.

| Suite | Covers |
|---|---|
| `test_eversolar_checksum` | Sum checksum, all-zero rejection, overflow |
| `test_eversolar_parser` | every payload layout, signed TEMP, uint32 energy.total, scale factors, partial frames, too-short/too-long frames, wrong checksum, wrong address, wrong function number |
| `test_driver_registry` | Registration, compile-time exclusion, unknown ID |
| `test_discovery` | Confidence scoring, tied scores → no auto-selection, inconsistent probes |
| `test_register_map` | float32 word order, NaN sentinels, validity bitmap |
| `test_measurements` | supported/valid/stale matrix, capability filtering |
| `test_commands` | Read-only rejection per command type, range validation, rate limiting |
| `test_device_context` | Bus errors reaching the metrics per transaction rather than per poll verdict, including the construction baseline and a counter wrap |
| `test_provisioning` | NVS round-trips, migrations, OTA gates, and that a config written before a field existed still loads |

Fixtures: `test/fixtures/` with frames from the reference, supplemented in Phase 3 with **real
recordings** from the TL3000-20, plus deliberately corrupted frames and a night scenario.

The `MockTransport` plays back recorded frames, so a full poll cycle runs without hardware.

**Note:** the fixtures that can be created now are *constructed* according to the
protocol as derived from the Perl code — they prove that the parser does what we think the
protocol is, not that this is the real protocol. Only Phase 3 (real hardware) can prove that.
That distinction is recorded in `test/fixtures/README.md`.
