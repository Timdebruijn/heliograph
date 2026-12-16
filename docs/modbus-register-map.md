# Modbus TCP register map (design)

This is a **virtual** Modbus TCP server with its own register map. The EverSolar TL3000-20
does not speak Modbus itself; the bridge decodes the manufacturer-specific protocol and publishes
the result here. So there is no relation whatsoever to registers "in the inverter" — this map is
entirely specific to this project.

Schema version: **1** (register 0-1). Increment on every breaking change.

## One master, many readers

That indirection is not a compromise, it is the point.

Modbus RTU has **one master**. An inverter's RS485 port answers one questioner, and a second
one does not politely queue — the two collide, replies go to whoever asked last, and both sides
log timeouts. This is the most common complaint across every comparable project: the SolaX
Home Assistant integration devotes a README section to it and recommends putting a TCP
multiplexer in front; the Huawei integration's FAQ attributes "failed to read from inverter"
to another client holding the connection, and tells you to disable the integration while you
use the vendor's commissioning app.

This bridge owns the bus. It is the only master on it, every exchange runs under a transport
lock, and one RS485 activity happens per poll iteration — a read, a discovery sweep or a
capture, never two. What it learns goes into the register map here.

The Modbus TCP server then serves **from that map**. It never touches the serial transport:
a TCP read is a memory read of the last poll's result, which is why it can answer
`modbus.max_clients` (default 4) of them at once without anything reaching the inverter.
Home Assistant, evcc, a Node-RED flow and an industrial SCADA can all read the same inverter
simultaneously. None of them can collide with another, because none of them is talking to the
inverter at all.

The cost is that you get **this** map rather than the inverter's own registers, and data is
as fresh as the last poll rather than on-demand. For a device that answers one questioner at a
time, that is the trade that makes it answerable by many.

## Conventions

| Topic | Choice |
|---|---|
| Addressing in source code | 0-based |
| Documentation | 0-based raw + 3xxxx/4xxxx notation |
| Float | IEEE-754 `float32`, 2 registers |
| Word order | **high word first** (big-endian, ABCD) |
| Byte order | big-endian (Modbus standard) |
| Measurements | **input registers** (FC4) |
| Port | 502 (configurable) |
| Unit ID inverter | `modbus.unit_id` (default 1) for device 1, **+1 per further device** |
| Unit ID diagnostics | 250 (configurable) |
| Concurrent clients | `modbus.max_clients` (default 4, max 8) |
| Idle timeout | `modbus.idle_timeout_seconds` (default 20, `0` = never) |

## How many clients can connect at once

Four by default, and the limit is real: past it the bridge accepts the TCP connection and closes
it again without answering a single request. From the client's side that looks like a server
that ignores you, not like a server that is full — so if a poller has gone quiet while others
work, check this first. The bridge logs a warning the moment every slot is in use.

Four covers Home Assistant plus a Prometheus scraper. It stops covering a bridge that also feeds
a SCADA poller and somebody's laptop, which is when to raise `modbus.max_clients`. The ceiling is
8: every slot costs a socket and a per-connection buffer, and the boards without PSRAM have no
room to find the real limit by hitting it.

`modbus.idle_timeout_seconds` decides how long a connected-but-silent client keeps its slot.
The two settings work against each other — a generous client limit with no timeout is how a
bridge ends up with every slot held by a client that stopped talking hours ago. Set it to `0`
only when you know the clients are long-lived and no one else is waiting for a slot.

Both take effect at the next restart.

## Several inverters: one unit id each

The bridge polls up to eight inverters on one RS485 bus. Each gets its **own Modbus unit id**,
consecutively from `modbus.unit_id`, in the same order as `/api/v1/devices`:

| Device | Unit ID (default config) |
|---|---|
| 1 (`driver`) | 1 |
| 2 (`additional_devices[0]`) | 2 |
| 3 (`additional_devices[1]`) | 3 |

**The register map below is identical at every unit id.** Point a client at a different unit and
everything is in the same place; there is no per-device offset and no address arithmetic. This is
what the Modbus specification's Unit Identifier is for — addressing a device on a serial
sub-network behind a gateway — so any client that can set a slave/unit id already supports it.

A bridge with one inverter is unchanged: it is served at `modbus.unit_id` exactly as before.

Two rules worth knowing:

- **The run is consecutive and stops rather than skipping.** If the ids would reach the
  diagnostics unit or run past 247 (the last valid Modbus slave address), the devices beyond
  that point are simply not served, and the boot log says how many and why. A hole in the run
  would be inexpressible: a client derives device N's id by adding.
- **The unit id follows the CONFIGURATION, not what started.** A device that fails to start
  still owns its unit id; that unit answers `inverter_online = 0` with NaN readings. The
  alternative — skipping it — would move every later inverter down one unit id, and a client
  reading unit 2 would get inverter 3's watts with no way to notice. A unit id is a wire
  contract; it must be a function of the settings page, not of how the last boot went.
- **Units 0 and 255 read device 1.** The Modbus TCP specification calls the unit byte unused for
  a server that is not a gateway, and clients that have no unit-id field send one of those two —
  Home Assistant's Modbus integration defaults to 0. Answering them means a configuration copied
  from a single-inverter example works rather than returning an exception.

**Which unit is which inverter** is in the boot log (`modbus: unit 2 -> modbus_profile-2`, one
line per device) and in `/api/v1/status`, where every entry of the `devices` array carries
`modbus_unit_id`. Do not count positions in the device list: that list omits devices that did
not start, and the unit ids do not.

The **diagnostics unit (250)** serves device 1's map. Its 800-899 block is bridge-wide and
identical at every unit anyway; the same is true of the poll and RS485 counters, which the
firmware keeps per bus rather than per device.

That last point is worth spelling out, because those counters sit at registers **52, 54, 56 and
58 — inside the per-device block**, where the layout suggests they are the unit's own. They are
not: every unit reports the whole bus's totals. Registers 3 (`inverter_online`), 5
(`data_stale`) and 50 (`seconds since poll`) *are* per device.

FC3 (Read Holding Registers) mirrors the same content as FC4, so clients that can only do FC3
(many PLCs, some EVCC configurations) also work. FC6/FC16 are disabled and
return exception **0x01 (Illegal Function)**: this server only serves readings, and inverter
control goes through the command path (see [security.md](security.md)).

## Invalid values — never zero

The project brief prohibits plausible-looking zero values for unknown fields. Therefore:

| Type | Value for unsupported / invalid / stale |
|---|---|
| `float32` | **NaN** (`0x7FC00000`) |
| `uint16` / `uint32` / `int32` | **all-ones** (`0xFFFF`, `0xFFFFFFFF`) as sentinel |

In addition there is a **validity bitmap** (600-699). A client that cannot handle NaN —
and there are quite a few, e.g. some Node-RED nodes — reads the bitmap first and then ignores
the registers in question. Both mechanisms are always consistent.

`0` therefore **always** means a genuinely measured zero (for example 0 W at night), never "unknown".

## Block layout

| Range | Content |
|---|---|
| 0-99 | Core: schema, status, main measurements |
| 100-199 | AC phases |
| 200-299 | DC/MPPT channels |
| 300-399 | Battery (empty for EverSolar) |
| 400-499 | House flows: grid import/export, load, net grid power (empty for EverSolar) |
| 500-599 | Status and errors |
| 600-699 | Capabilities + validity bitmap |
| 700-799 | Identity strings |
| 800-899 | Bridge diagnostics |

## Core block (0-99)

| Raw | 3xxxx | Regs | Type | Meaning | EverSolar |
|---|---|---|---|---|---|
| 0 | 30001 | 2 | uint32 | Register map schema version | 1 |
| 2 | 30003 | 1 | uint16 | Bridge online (1/0) | ✔ |
| 3 | 30004 | 1 | uint16 | Inverter online (1/0) | ✔ |
| 4 | 30005 | 1 | uint16 | Data valid (1/0) | ✔ |
| 5 | 30006 | 1 | uint16 | Data stale (1/0) | ✔ |
| 6 | 30007 | 1 | uint16 | Status code: the driver's raw value (`OP_MODE` on EverSolar; a profile's own code space with `[status_register]`) | ✔ |
| 7 | 30008 | 1 | uint16 | Error code | ✖ `0xFFFF` |
| 10 | 30011 | 2 | float32 | Total AC power (W) | ✔ `PAC` |
| 12 | 30013 | 2 | float32 | AC voltage L1 (V) | ✔ `VAC` |
| 14 | 30015 | 2 | float32 | AC current L1 (A) | ✔ `IAC` |
| 16 | 30017 | 2 | float32 | Grid frequency (Hz) | ✔ `FREQUENCY` |
| 20 | 30021 | 2 | float32 | Total DC power (W) | ✔ *calculated* |
| 22 | 30023 | 2 | float32 | DC voltage MPPT1 (V) | ✔ `VPV` |
| 24 | 30025 | 2 | float32 | DC current MPPT1 (A) | ✔ `IPV` |
| 30 | 30031 | 2 | float32 | Inverter temperature (°C) | ✔ `TEMP` |
| 40 | 30041 | 2 | float32 | Energy today (kWh) | ✔ `E_TODAY` |
| 42 | 30043 | 2 | float32 | Total energy (kWh) | ✔ `E_TOTAL` uint32 |
| 44 | 30045 | 2 | uint32 | Operating hours (h) | ✔ `HOURS_UP` |
| 50 | 30051 | 2 | uint32 | Seconds since last valid poll | ✔ |
| 52 | 30053 | 2 | uint32 | Successful polls | ✔ |
| 54 | 30055 | 2 | uint32 | Failed polls | ✔ |
| 56 | 30057 | 2 | uint32 | Checksum errors | ✔ |
| 58 | 30059 | 2 | uint32 | RS485 timeouts | ✔ |
| 60 | 30061 | 2 | int32 | Wifi RSSI (dBm) | ✔ |
| 62 | 30063 | 2 | uint32 | Bridge uptime (s) | ✔ |

Deviation from the proposal in the project brief: **none**. The map was adopted as proposed.

Two remarks:

- **Register 20 (total DC power)** is not provided by the inverter. It is
  `VPV × IPV` (+ `VPV2 × IPV2` with 2 strings). That is a derived value, not a measurement. In the
  internal model it carries a `derived` flag; **Modbus cannot express that distinction**
  and publishes it as a plain valid value. Anyone who needs the derived status must
  use REST or MQTT. This register is therefore deliberately less strict than the rest of
  the map, since it does not say the value is derived. The alternative (omitting it) costs
  more than it delivers, since virtually every consumer expects DC power.
- **Register 7 (error code)** stays `0xFFFF`. The EverSolar protocol has no readable
  error code field (see `docs/eversolar-protocol.md`). A zero here would suggest "no error".
  For a driver that does report one, a code above `0xFFFD` does not fit 16 bits and reads
  `0xFFFE`: a fault is present, read the full code over REST or MQTT. The register is never
  truncated, because that would turn one fault code into another. Register 501 mirrors it.
- **Registers 60 and 807 (Wifi RSSI)** read all-ones while wifi is down, never 0, which would
  read as a perfect signal. All-ones is bit-identical to a signed -1 dBm, a reading no real
  connection produces, so test for the sentinel rather than the sign.

## AC phases (100-199)

20 registers per phase, starting at 100. How many are populated follows the device, not
the driver: a single- or dual-string EverSolar fills only L1, while the three-phase
payload fills L2 and L3 as well. An unpopulated phase reads NaN, not zero.

| Offset in block | Regs | Type | Meaning |
|---|---|---|---|
| +0 | 2 | float32 | Voltage (V) |
| +2 | 2 | float32 | Current (A) |
| +4 | 2 | float32 | Power (W) |

| Phase | Base | EverSolar |
|---|---|---|
| L1 | 100 | voltage+current ✔, power NaN |
| L2 | 120 | everything NaN |
| L3 | 140 | everything NaN |

## DC/MPPT (200-299)

20 registers per MPPT, starting at 200.

| Offset | Regs | Type | Meaning |
|---|---|---|---|
| +0 | 2 | float32 | Voltage (V) |
| +2 | 2 | float32 | Current (A) |
| +4 | 2 | float32 | Power (W, derived) |

| MPPT | Base | EverSolar |
|---|---|---|
| 1 | 200 | ✔ |
| 2 | 220 | ✔ *only with 2-string layout*, otherwise NaN |
| 3 | 240 | — (NaN; no EverSolar model has a third string) |
| 4 | 260 | — |
| 5 | 280 | — |

**Five slots, and that is the ceiling for schema version 1.** The battery block starts at 300, so
a sixth string cannot be added without moving a published region — which would break every client
that indexes by address. That is why the canonical vocabulary stops at `dc.mppt_5`. A device with
more trackers still reports its real count at register 621; the strings beyond the fifth are
simply not published, rather than being folded into another string's registers.

## Battery (300-399) and house flows (400-499)

Mostly reserved. For EverSolar everything here is NaN with its validity bit clear; a
profile-driven hybrid populates whichever of these its register map declares.

| Raw | Regs | Type | Meaning |
|---|---|---|---|
| 300 | 2 | float32 | `battery.soc` |
| 302 | 2 | float32 | `battery.voltage` |
| 304 | 2 | float32 | `battery.charge_power` |
| 306 | 2 | float32 | `battery.discharge_power` |
| 400 | 2 | float32 | `grid.import_power` |
| 402 | 2 | float32 | `grid.export_power` |
| 404 | 2 | float32 | `load.power` — what the house is drawing, positive = consuming |
| 406 | 2 | float32 | `grid.power` — net grid flow, **signed**: positive = importing, negative = exporting |

The per-input battery channels (`battery.port_1.*`, `battery.port_2.*`) are not on Modbus TCP;
MQTT, REST measurements and Prometheus carry them. Appending them later moves no address.
Neither is `grid.connected`, a yes/no rather than a float32 reading.

`load.power` sits here rather than in a region of its own: it is a house-level flow like the two
grid rails above, and it is appended after them so no published address moves. It is **not**
derivable from grid flow on a hybrid, where the house can be fed by PV, by the battery, by the
grid, or by any mix.

## Status and errors (500-599)

| Raw | Regs | Type | Meaning |
|---|---|---|---|
| 500 | 1 | uint16 | Status code (raw, = reg 6) |
| 501 | 1 | uint16 | Error code (= reg 7) |
| 502 | 1 | uint16 | Consecutive failed polls |
| 510 | 16 | string | `status_text`, ASCII, null-padded (32 characters) |

## Capabilities + validity bitmap (600-699)

| Raw | Regs | Type | Meaning |
|---|---|---|---|
| 600 | 4 | bitmap64 | `InverterCapability` read bits |
| 604 | 4 | bitmap64 | `InverterCapability` write bits (all 0 for a read-only driver) |
| 610 | 8 | bitmap128 | **Validity bitmap** of the core measurements |
| 620 | 1 | uint16 | Number of AC phases (EverSolar: 1) |
| 621 | 1 | uint16 | Number of MPPTs (EverSolar: 1 or 2, from frame length) |
| 622 | 1 | uint16 | Battery present (0/1) |
| 623 | 1 | uint16 | Driver read-only: 1 when the driver declares no write capability |

The bit indices are listed in the table further down and are fixed in `ValidityBit` in
`src/outputs/modbus_tcp/register_map.h`. That order is part of the schema version and must not
change within version 1.

Register 623 = 1 tells a client up front that the driver cannot write at all. Writes to this
Modbus TCP server are refused either way (FC6/FC16 answer an exception); inverter control goes
through REST or MQTT.

## Identity strings (700-799)

ASCII, null-padded, 2 characters per register, big-endian.

| Raw | Regs | Chars | Field |
|---|---|---|---|
| 700 | 16 | 32 | Manufacturer |
| 716 | 16 | 32 | Model |
| 732 | 16 | 32 | Serial number |
| 748 | 8 | 16 | Inverter firmware version |
| 756 | 8 | 16 | Driver ID |
| 764 | 8 | 16 | Bridge firmware version |

Unknown strings are entirely `0x00` — an empty string here is unambiguously "unknown",
there is no possible confusion with a valid value.

## Bridge diagnostics (800-899, also on Unit ID 250)

| Raw | Regs | Type | Meaning |
|---|---|---|---|
| 800 | 2 | uint32 | Uptime (s) |
| 802 | 2 | uint32 | Free heap (bytes) |
| 804 | 2 | uint32 | Minimum free heap (bytes) |
| 806 | 1 | uint16 | Reset reason (`esp_reset_reason_t`) |
| 807 | 1 | uint16 | Wifi RSSI (int16) |
| 810 | 2 | uint32 | Wifi reconnects |
| 812 | 2 | uint32 | MQTT reconnects |
| 814 | 2 | uint32 | Modbus client connections |
| 816 | 2 | uint32 | REST requests |
| 818 | 2 | uint32 | Invalid frames |
| 820 | 3 | uint16[3] | Firmware version major/minor/patch |
| 824 | 2 | uint32 | Total external PSRAM in bytes — `0xFFFFFFFF` = no PSRAM on this board |
| 826 | 2 | uint32 | Free external PSRAM in bytes — `0xFFFFFFFF` = no PSRAM on this board |
| 828 | 1 | uint16 | `1` = a crash dump is waiting in flash; read the task and PC from `/api/v1/diagnostics` |
| 850 | 1 | uint16 | Relay count — `0xFFFF` = no relay hardware on this board |
| 851 | 1 | uint16 | Relay state bitmask (bit *i* = relay *i* energised); `0xFFFF` without hardware |

## Examples

### mbpoll

```bash
# AC power (float32, high word first) — raw 10, mbpoll is 1-based
mbpoll -m tcp -a 1 -t 4 -r 11 -c 2 -0 heliograph.local
# All core registers
mbpoll -m tcp -a 1 -t 4 -r 1 -c 64 -0 heliograph.local
```

A complete, working client is in [`tools/read_modbus.py`](../tools/read_modbus.py) —
it checks the schema version, reads the validity bitmap and handles NaN correctly.

### Python (pymodbus 3.x)

**Note the API changes.** This example has been verified against **pymodbus 3.14** (2026-07):

- `slave=` is now called `device_id=`;
- `pymodbus.payload` (`BinaryPayloadDecoder`) **no longer exists** — use
  `client.convert_from_registers()`.

Older examples found online still use the removed API.

```python
from pymodbus.client import ModbusTcpClient
from pymodbus.client.mixin import ModbusClientMixin

c = ModbusTcpClient("heliograph.local", port=502)
c.connect()

rr = c.read_input_registers(address=10, count=2, device_id=1)
watts = c.convert_from_registers(
    rr.registers, ModbusClientMixin.DATATYPE.FLOAT32, word_order="big"
)
# NaN means unknown: not supported by this driver, or stale. Never 0.
print("unknown" if watts != watts else f"{watts:.1f} W")
c.close()
```

Anyone who wants to be version-independent can decode it themselves — two registers, high word first:

```python
import struct
watts = struct.unpack(">f", struct.pack(">HH", *rr.registers))[0]
```

### Home Assistant (`configuration.yaml`)

```yaml
modbus:
  - name: heliograph
    type: tcp
    host: heliograph.local
    port: 502
    sensors:
      - name: Solar AC Power
        slave: 1
        address: 10
        input_type: input
        data_type: float32
        swap: false          # high word first
        unit_of_measurement: W
        device_class: power
        state_class: measurement
      - name: Solar Energy Total
        slave: 1
        address: 42
        input_type: input
        data_type: float32
        swap: false
        unit_of_measurement: kWh
        device_class: energy
        state_class: total_increasing
```

MQTT discovery is the simpler route for Home Assistant; this Modbus config is intended for
those who already use Modbus.

### EVCC (custom meter)

There is **no** EVCC template for this custom-built map — it has to be done manually:

```yaml
meters:
  - name: pv1
    type: custom
    power:
      source: modbus
      uri: heliograph.local:502
      id: 1
      register:
        address: 10
        type: input
        decode: float32
```

### Node-RED

Use `modbus-read`: FC `InputRegister`, address `10`, quantity `2`, unit ID `1`. Then add
a `function` node that converts two words to float32 (high word first) **and catches NaN** —
`Buffer.from` + `readFloatBE`, then `if (Number.isNaN(v)) return null;`.

## Validity bitmap — bit indices (schema v1)

Fixed in `ValidityBit` in `src/outputs/modbus_tcp/register_map.h`. Within schema version 1
these **must not** change; only append at the end.

| Bit | Measurement | Bit | Measurement |
|---|---|---|---|
| 0 | `ac.power.total` | 15 | `ac.phase_l2.current` |
| 1 | `ac.phase_l1.voltage` | 16 | `ac.phase_l2.power` |
| 2 | `ac.phase_l1.current` | 17 | `ac.phase_l3.voltage` |
| 3 | `ac.frequency` | 18 | `ac.phase_l3.current` |
| 4 | `dc.power.total` | 19 | `ac.phase_l3.power` |
| 5 | `dc.mppt_1.voltage` | 20 | `dc.mppt_1.power` |
| 6 | `dc.mppt_1.current` | 21 | `dc.mppt_2.voltage` |
| 7 | `inverter.temperature` | 22 | `dc.mppt_2.current` |
| 8 | `energy.today` | 23 | `dc.mppt_2.power` |
| 9 | `energy.total` | 24 | `battery.soc` |
| 10 | `inverter.operating_hours` | 25 | `battery.voltage` |
| 11 | status code | 26 | `battery.charge_power` |
| 12 | error code | 27 | `battery.discharge_power` |
| 13 | `ac.phase_l1.power` | 28 | `grid.import_power` |
| 14 | `ac.phase_l2.voltage` | 29 | `grid.export_power` |
| 30 | `dc.mppt_3.voltage` | 35 | `dc.mppt_4.power` |
| 31 | `dc.mppt_3.current` | 36 | `dc.mppt_5.voltage` |
| 32 | `dc.mppt_3.power` | 37 | `dc.mppt_5.current` |
| 33 | `dc.mppt_4.voltage` | 38 | `dc.mppt_5.power` |
| 34 | `dc.mppt_4.current` | 39 | `load.power` |
| 40 | `grid.power` | | |

Bit `n` is in register `610 + n/16`, at bit position `n % 16`.

**Guarantee:** the bitmap and the NaN sentinel never contradict each other. A bit is 1 if and
only if the corresponding float register is not NaN. This is enforced by
`test_validity_bitmap_and_nan_always_agree`.

## Stale data does not count as a measurement

When `data_stale = 1`, the bridge publishes the measurements as **NaN**, not as the last
known value. The last value does remain in the internal model and is visible via REST/MQTT with a
`stale` flag — but Modbus has no way to indicate "this number is old", so a
consumer would treat it as current. Unknown is therefore the better answer here.

## Open items

- Whether `energy.today` remains usable as `total_increasing` around midnight (reset to 0)
  depends on the inverter's behavior — to be determined in Phase 9.

Registers 850-851 are **read-only observation** of the bridge relays (DRM contacts).
Relay control never goes through Modbus: the unauthenticated Modbus surface only
observes, and commands go through the admin-gated REST/MQTT paths and their gates.
