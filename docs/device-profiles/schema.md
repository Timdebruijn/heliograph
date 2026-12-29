# Device profile schema

A device profile is one TOML file in `profiles/<vendor>/` describing how to read one
device family over a register-map protocol. At build time `tools/gen_profiles.py`
validates every profile and generates the C++ tables the driver polls from
(`src/drivers/modbus_profile/profiles_generated.cpp` — generated, git-ignored, never
edited). A broken profile fails the **build** with a validation message; nothing invalid
can reach a running device.

Start from [`profiles/_template.toml`](../../profiles/_template.toml). The research
workflow (how to find registers for your device) is in
[adding-a-device.md](../adding-a-device.md).

Validate without building:

```console
$ python3 tools/gen_profiles.py --check
gen_profiles.py: 10 profile(s) valid: deye_sun_xk_sg, goodwe_et_hybrid, mic_tl_x, ...
```

Files whose name starts with `_` (like the template) are skipped.

A key that a section does not have is refused, not ignored: `scal = 0.1` on a `[[register]]` row
fails the build instead of publishing the raw integer, and the message suggests `scale`. The
sections are the ones on this page; each takes the keys in its table and no others, and an
`options` entry takes `value` and `label`.

## `[profile]` — one per file

| Key | Type | Required | Meaning |
|---|---|---|---|
| `driver` | string | yes | The C++ driver that consumes this profile. Only `"modbus_profile"` is table-driven today; see [Scope](#scope) for what qualifies. |
| `id` | string | yes | Stable lowercase identifier (`[a-z][a-z0-9_]*`), unique across all profiles. Users select it with the driver's `profile` option; treat it as API, never rename it. |
| `display_name` | string | yes | Human-readable model name, e.g. `"Growatt SPH (3-6 kW)"`. Becomes the reported model identity. |
| `manufacturer` | string | yes | The vendor, e.g. `"Growatt"`. One driver serves every brand, so the profile is the only thing that knows this; it is what Home Assistant shows as the device's maker. |
| `status` | string | no (`"experimental"`) | How far **this map** has been proven: `experimental`, `beta`, `stable` or `deprecated`. See [Status](#status). |
| `default` | bool | no (false) | Profile used when the `profile` option is unset. Exactly **one** profile per driver must set this. |
| `phases` | int | yes | AC phases, 1–3. |
| `mppts` | int | yes | MPPT/string inputs, 0–8. |
| `battery` | bool | yes | `true` for hybrids with an attached battery; drives the `ReadBatteryState` capability and battery discovery entities. |
| `transports` | array | no (`["rtu"]`) | Which transports the device family supports: `"rtu"` and/or `"tcp"`. Declaring `"tcp"` is schema-forward: the bridge has no Modbus TCP *client* transport yet, so a TCP-only profile cannot be polled today. |
| `min_request_interval_ms` | int | no (0) | Least time between two requests on the bus, 0–2000. Set it only when the vendor's document asks for one. See [Request interval](#request-interval). |

## Status

The rungs mirror the driver support levels, because "how much should I trust this" has one
answer shape whether it is asked about code or about a table:

| | |
|---|---|
| `experimental` | Transcribed from a vendor document or a mature open-source map. Has never met the device. |
| `beta` | Confirmed against real hardware, not yet run long enough to trust unattended. |
| `stable` | Validated and soak-tested. |
| `deprecated` | Superseded or known wrong. Kept so a stored configuration still resolves to something instead of silently falling back to another family's map. |

**This is the profile's own property and is never inherited from the driver.** One driver reads
every table here, so its `DriverSupportLevel` can only ever describe the least-proven profile in
the build. Without a per-profile answer, the first map confirmed on hardware would promote the
driver and carry every unconfirmed map up with it — a Huawei table that has never met a Huawei,
wearing the same badge as one somebody watched all day. A test asserts that relationship rather
than today's values, so it keeps holding after a promotion.

The default is the **lowest** rung on purpose: a profile that forgets to declare a status must
understate what we know, never overstate it. Declare it anyway — a default nobody reads is a
default nobody revisits.

What promotes a profile is a **register-by-register comparison against the device's own display,
at the same moment**, reported on the issue tracker. Agreement between two written sources is
not confirmation from a device; the word-order defect that cost six Sungrow rows a factor of
65536 sat behind two agreeing sources.

The status reaches the user: it is shown in the profile dropdown next to the model name, emitted
as `allowed_labels` on the driver's `profile` option in `GET /api/v1/drivers`, and carried in
the Status column of [the coverage matrix](../drivers/coverage.md).

## Request interval

Some vendors ask the master to leave a minimum time between commands. `min_request_interval_ms`
makes the driver wait before each of its requests until that much time has passed since the
previous Modbus request **on the bus**, whichever device that one was for. It counts from the end
of the request, so the reply falls inside the interval and a timeout of 1 s already covers an
interval of 1000.

It costs poll time: each block takes at least the interval, and so does each device on the bus.
Three devices with three blocks each and an interval of 1000 need nine seconds for one round. A
shorter poll interval than that is not an error, but the readings then arrive once per round.

The wait applies to this profile's own requests. A device without an interval that shares the bus
does not wait after a request to one that has it, and neither does a register read over the API.

## `[serial]` — optional

The RS485 line settings this device family actually ships with. Omit when unsure: the
driver descriptor's generic candidates (which discovery tries) then apply.

| Key | Type | Required | Meaning |
|---|---|---|---|
| `baud` | int | yes | One of the standard rates (2400–115200). |
| `parity` | string | no (`"none"`) | `"none"`, `"even"` or `"odd"`. |
| `stop_bits` | int | no (1) | 1 or 2. |

## `[tcp]` — optional, requires `"tcp"` in `transports`

| Key | Type | Required | Meaning |
|---|---|---|---|
| `port` | int | no (502) | Modbus TCP port. |

## `[[block]]` — 1 to 8 per file

The contiguous register ranges the driver reads each poll cycle, one Modbus transaction
per block.

| Key | Type | Required | Meaning |
|---|---|---|---|
| `space` | string | yes | `"input"` (function 04) or `"holding"` (function 03). |
| `start` | int | yes | First register, 0–65535. |
| `count` | int | yes | Registers in the block, 1–125 (the Modbus per-read limit). |
| `probe` | bool | no (`false`) | This block exists to answer a question, not to feed a measurement. See below. |

Rules enforced by the build:

- at most **8** blocks (the driver's scratch-buffer limit);
- `start + count` must stay inside the 16-bit register address space;
- every mapped register must be covered by a block (including the second word of a
  32-bit value);
- a mapped register may **not** live only inside a `probe` block.

A block the device refuses with a Modbus exception is skipped at runtime, not fatal —
deliberately, so a profile may probe ranges that only exist on some firmware generations
and the TRACE dump shows which ones this unit actually has.

### `probe = true`

Mark a block that maps nothing and exists only so the raw TRACE dump answers a question — most
often "which register generation does this model speak?". Two things follow:

- its read failures are **excluded from the RS485 bus counters** (`heliograph_rs485_*_total`);
- mapping a measurement into it becomes a build error, because the exclusion would then hide
  real bus errors on a range the profile depends on.

The exclusion is the point. A Modbus device *should* answer an unknown range with an exception,
which was never counted as a bus error — but nothing forces it to, and a unit that answers with
silence instead would otherwise add a timeout to the metrics on **every poll**, forever, on an
installation with nothing wrong with it. A probe block's silence is a fact about the register
map, not about the wire. See [prometheus.md](../prometheus.md).

## `[[register]]` — 1 or more per file

One canonical measurement fed by one register (or register pair).
Decoded as `value = raw * scale + offset`, after sign extension for `s16`/`s32`. `raw` is the
whole value (one register, or the pair for a 32-bit type) unless the row says otherwise with
`bit` or `byte`.

| Key | Type | Required | Meaning |
|---|---|---|---|
| `measurement` | string | yes | Canonical id from [canonical-measurements.md](canonical-measurements.md). Each id may be mapped at most once per profile. |
| `display_name` | string | yes | Human name for dashboards/Home Assistant. |
| `space` | string | yes | `"input"` or `"holding"`. |
| `address` | int | yes | First register. A 32-bit type also reads `address + 1`; the **high word comes first** by default (what nearly every Modbus inverter does). Set `word_order` when a source says otherwise. |
| `type` | string | yes | `u16`, `s16`, `u32`, `s32`. `s*` is two's-complement signed — use it for anything that can be negative (power that can flow both ways, temperatures). |
| `scale` | number | no (1.0) | Multiplier for the raw integer. A device reporting tenths uses `0.1`. Must not be 0. **May be negative** — see below. |
| `offset` | number | no (0.0) | Added after scaling. For registers that store a *biased* value so it never goes negative on the wire: several vendors report `1000` for 0 °C, which is `scale = 0.1, offset = -100`. |
| `word_order` | string | no (`"high_first"`) | 32-bit values only. `"low_first"` when the device stores the LOW half at the lower address. Refused on a 16-bit row and on write rows. |
| `invalid` | int | no | A raw value the device uses to mean "not available" (e.g. `0x7FFF`, `0xFFFF`). A matching register is left **undeclared** rather than published. Compared before sign extension; must fit the register width, or one byte on a `byte` row. Refused on write rows. |
| `bit` | int | no | `0`–`15`: read one bit of a flag register instead of its value. The reading is `(raw >> bit) & 1`, published as a yes/no (a `binary_sensor` in Home Assistant). Required on, and only allowed on, a yes/no id such as `grid.connected`. Needs `type = "u16"`; `unit`, `scale`, `offset`, `invalid`, `word_order` and `byte` are refused on such a row. |
| `byte` | string | no | `"low"` or `"high"`: read one byte of a register that holds two readings. That byte, 0–255, becomes `raw`, so `scale`, `offset` and `invalid` apply to it. Needs `type = "u16"`. Refused together with `bit` and on write rows. See [Two readings in one register](#two-readings-in-one-register). |
| `unit` | string | yes | One of `W` `V` `A` `Hz` `°C` (or `C`) `kWh` `h` `%` `dBm` `s`. The measurement *type* (Power, Voltage, …) is derived from the unit, so you never touch internal enums. |

### Sentinels: when a device says "unknown" in numbers

Some vendors do not answer an unavailable reading with an exception or a zero — they answer with
a fixed pattern, one per register width. Decoded as a number that is not obviously wrong: an
inverter asleep for the night reports 3276.7 °C, and a hybrid map pointed at an inverter with no
battery reports 6553.5 % state of charge, all night, every night.

`invalid` names that pattern. A register holding it is skipped — exactly as a register whose
block was never read is skipped, and with the same consequences: a channel that has never been
seen stays undeclared, and one that WAS read successfully on an earlier poll keeps its last value
until the normal staleness window expires, after which every output publishes null. The rule is
the one that applies everywhere here: **missing is not zero**, and a channel we cannot read is
absent rather than invented.

Take the value from documentation, not from a hunch about what looks like a sentinel. A real
reading can sit right next to one (`0x7FFE` is a perfectly good temperature), and the comparison
is exact for that reason.

### Correcting a sign convention

A **negative `scale`** negates the reading, which is how a device that reports the opposite sign
convention to ours gets corrected in the profile. The canonical convention is
`battery.power` positive while *charging* (see
[canonical-measurements.md](canonical-measurements.md)); a device reporting positive while
discharging maps with `scale = -1`.

Only do this when a source *states* the direction. If the register is documented merely as
"battery power" with no sign convention given, leave the row out and settle it on the bench —
getting it backwards produces a dashboard that is confidently inverted, which is worse than a
missing channel.

Neither `offset` nor a negative `scale` is accepted on a `[[write]]` row: the write path computes
`raw = value / scale`, refuses a negative raw, and does not invert an offset. The build rejects
both rather than emitting a row that passes review and then silently refuses or mis-writes every
value.

### Flag registers

Some registers pack independent yes/no states into bits, such as which AC relays are closed. One
row reads one bit, so a register with several useful bits is mapped once per bit, each to its
own measurement:

```toml
[[register]]
measurement  = "grid.connected"
display_name = "Grid Connected"
space        = "holding"
address      = 552
type         = "u16"
bit          = 2
```

Read what a bit *is* from the source, not from the values you happen to see: a relay bitmask
that reads `7` and later `3` looks like a phase dropping out, while it is the grid relay
opening.

### Two readings in one register

Some devices put two small numbers in one 16-bit register, such as a battery's charge level in
the low byte and a second percentage in the high byte. Read as a whole word that register is
neither: 80 % under a high byte of 100 comes out as 25680 %. `byte` picks the half, and each
half is its own row, so the same `address` appears twice:

```toml
[[register]]
measurement  = "battery.soc"
display_name = "Battery SoC"
space        = "input"
address      = 5
type         = "u16"
byte         = "low"
unit         = "%"
```

The **low** byte is the least significant one, `raw & 0xFF`; the **high** byte is `raw >> 8`.
That is a statement about the register's value, not about the order of bytes on the wire, which
Modbus fixes and the bridge has already undone. A source written for a vendor's own framing
may list the bytes in transmission order, so check which half it means against a value you can
recognise.

Everything else on the row then describes the byte. `invalid` is a byte value (`0xFF`, not
`0xFFFF`), compared with this half only: a sentinel in the other half says nothing about this
one. The type must be `u16`. A byte has no sign of its own, so `s16` is refused; and in a 32-bit
value "low" could mean either word, so map the register that holds the byte as its own `u16`.

Two things this does not do. A field that is not a whole byte (three bits of mode, a nibble) has
no key, because no shipped profile needs one; open an issue with the register and its source.
And it is for reading: a `[[write]]` row refuses `byte` for the same reason it refuses `bit`,
which is that FC06 writes all sixteen bits and would overwrite the other half. A `byte` row does
not count as the [read-back](write-path.md#a-read-back-is-required) of a setpoint either: it sees
half of what FC06 set, so it could agree with a write that had overwritten the other half. That
is stricter than a device needs which reports a setpoint in one byte of a *different* register;
none has come up.

## `[status_register]` — optional: what the inverter is doing

One register that holds the operating state, and a table of what its values mean. The bridge
publishes the code and its name as the device status, on every output that carries one.

```toml
[status_register]
space   = "holding"
address = 500
values  = { 0 = "Standby", 1 = "Self-check", 2 = "Normal", 3 = "Alarm", 4 = "Fault" }
```

| Key | Type | Required | Meaning |
|-----|------|----------|---------|
| `space` | string | yes | `"holding"` or `"input"`. |
| `address` | int | yes | Must sit inside a `[[block]]` that is not a probe block. |
| `values` | table | yes | Register value (0–65535) to name. At least one entry. |

A value missing from the table is published as `Unknown (<n>)`, never given a meaning. The
code itself is the device's own value, so its meaning is whatever this table says, not a
bridge-wide code space. When a poll reads other blocks but skips the status register's, the
device reports no status rather than the last one or code 0. A poll that fails outright leaves
the state alone, as for every driver, and the outputs then mark the data stale. Without this
section a profile reports no status at all, as before.

## `[[write]]` — optional: writable setpoint registers

**Read-only is the default.** A register is writable only when declared here — and even then
it is *dormant* until the row carries `verified = true`, meaning somebody wrote it on real
hardware, read it back, and confirmed the device acted on it. No row in this repository sets
that today, and the generator refuses it on a row whose setpoint the profile does not also read
back as a `[[register]]` (see [write-path.md](write-path.md#a-read-back-is-required)). The one
exception to "dormant" is deliberate and per device: the driver option
`allow_unverified_writes = true` serves unverified rows (those with a read-back) on that device
only, so the bench check can run through the bridge itself. The section exists so write-register
research can be recorded, reviewed and bounds-checked long before anything acts on it.

The driver's write path itself is implemented (FC06, one holding register, echo verified).
**What it cannot do — 32-bit setpoints, FC16, enum modes like a battery work mode — is in
[write-path.md](write-path.md), and a row it cannot serve is refused rather than approximated.**
Read that before adding a `[[write]]` row, or you may write a row that validates and can never
be dispatched.

| Key | Type | Required | Meaning |
|---|---|---|---|
| `command` | string | yes | Canonical numeric setpoint this register implements — one of the ids from `python3 tools/gen_profiles.py --list-commands` (e.g. `set_export_limit_watts`, `set_battery_charge_limit_watts`). One row per command. |
| `display_name` | string | yes | Human name. |
| `space` | string | yes | Must be `"holding"` — Modbus writes target holding registers; input registers are read-only by definition. |
| `address` | int | yes | First register. Does *not* need to be inside a read `[[block]]` (write-only registers exist). |
| `type` | string | yes | `u16`, `s16`, `u32`, `s32`. Raw value = `value / scale`. |
| `function` | string | no (derived) | `"write_single"` (FC 06) or `"write_multiple"` (FC 16). Defaults to FC 06 for one word, FC 16 for two. **The driver serves FC 06 only**: a row set to `"write_multiple"` validates and is then refused at dispatch, so setting it is a way to *record* that a firmware demands FC 16 — deliberately dormant, not a way to enable it. See [write-path.md](write-path.md). |
| `scale` | number | no (1.0) | Same semantics as read registers. |
| `unit` | string | yes (numeric rows) | Same set as read registers. Refused on a mode row — a selection has no unit. |
| `minimum` / `maximum` | number | **yes** (numeric rows) | Bounds in canonical units. Mandatory — the dispatcher refuses unbounded writes, so the schema refuses unbounded rows. `minimum` must be ≥ 0 (the write path refuses a negative raw value), and `maximum / scale` must fit the `type` (an `s16` past 32767 would land as a negative number). Refused on a mode row. |
| `options` | array | **yes** (mode rows) | The selectable modes: `[{ value = 0, label = "Self-consumption" }, …]`, with the vendor's own numbering. Only for `set_battery_operating_mode`; refused on a numeric row, and required on a mode one. At most 16. |
| `step` | number | no (1) | Setpoint granularity. Refused on a mode row, like `minimum`/`maximum`/`unit`: all four describe a range, and a mode row is a list. |
| `verified` | bool | no (**false**) | `true` only after the row is confirmed on real hardware. An unverified row is documentation, not a capability — unless the device opts in with `allow_unverified_writes`. |

Value-less commands (`start`, `stop`, `synchronize_time`) cannot be expressed as a write row —
"which value means start?" is driver semantics, not a register mapping. If a first device needs
one, that is a schema extension to design then, not to guess now.

Mode setpoints (`set_battery_operating_mode`) **can** be expressed, by declaring `options`
instead of bounds — see [write-path.md](write-path.md#mode-setpoints-supported-with-one-hard-limit),
including the one thing they cannot do: a mode packed into part of a shared register.

## `[bus_address]` — optional: changing the device's own address

The holding register that carries the device's Modbus address, and the serial number that proves
which device was moved. With this section the bridge can readdress the device on request (see
[Changing a bus address](../rest-api.md#changing-a-bus-address)); it never does so by itself.

```toml
[bus_address]
address      = 30
serial_start = 23
serial_count = 5
verified     = false
```

| Key | Type | Required | Meaning |
|-----|------|----------|---------|
| `address` | int | yes | Holding register with the address. Written with FC06, whole register, unscaled. |
| `serial_start` | int | yes | First holding register of the serial number. Need not be inside a `[[block]]`. |
| `serial_count` | int | yes | Registers in it, 1–16. Two ASCII characters each, high byte first. |
| `verified` | bool | no | `true` only after the change was seen to work, and to survive a power cycle, on a real device. Default `false`: the caller must then accept the risk explicitly. |

A device whose serial number is not in holding registers, or not ASCII, cannot use this section.
The bridge writes nothing to a device it cannot tell apart from its neighbour.

## What a profile can NOT express

By design. Stating the boundary saves contributors wasted effort:

- **Protocol logic.** Handshakes, registration sequences, session state, non-Modbus
  framing — that is a *codec*, written in C++ per protocol family (see
  `src/drivers/eversolar_legacy/` for what that looks like). A profile only maps
  registers of an existing codec.
- **Computed values.** No arithmetic between registers (e.g. power = V × I). If a
  device needs a derived channel, that is a small driver change — open an issue.
  One is built in: a profile that maps string power for every tracker in `mppts` but no
  `dc.power.total` gets the sum of those strings, marked `derived`. It is left out for
  any poll in which one of the strings was not read.
- **Acting on writes.** A `[[write]]` row *records* a writable register; it cannot
  *enable* writing. That requires `verified = true` (or the device's
  `allow_unverified_writes` opt-in) plus the write gates — see the `[[write]]` section above.
- ~~**Word-order variants.**~~ Supported since a vendor datasheet turned up specifying
  low-word-first for a register that same datasheet recommends using — see `word_order`
  above. High-word-first remains the default and is what nearly every device does. Getting
  this wrong is not subtle in one direction and invisible in the other: 2 kW read the wrong
  way round is about 34 MW, while a large value read the wrong way round can land near zero.

## Scope

`driver = "modbus_profile"` today. That driver is the generic consumer for Modbus-RTU
register-map devices, whatever the badge on the front: the brand lives in the profile's
`manufacturer` field, not in the driver. A genuinely different register-map protocol family
would get its own table-driven driver and reuse this same profile pipeline.

The id was `growatt_modbus` up to config version 1, when every profile it served was one
vendor's map. Stored configurations are migrated on load
(`src/config/configuration_store.cpp`); profile ids themselves never changed.
