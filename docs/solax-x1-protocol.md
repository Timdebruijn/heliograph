# SolaX X1 series — PMU-family RS485 protocol

Driver: `src/drivers/solax_x1/`. Framing shared with the other PMU-family driver:
`src/protocols/pmu/` (AA 55 header, 2+2 byte addressing, control/function codes, 16-bit
sum checksum, response = request function | 0x80).

**STATUS: transcribed, not hardware-confirmed.** Sources: syssi/esphome-solax-x1-mini
(Apache-2.0; hardware-tested against X1 Mini G1/G2/G3; protocol knowledge re-implemented,
no code copied) and the official "SolaxPower Single Phase External Communication Protocol
X1 Series V1.2" document. First hardware attempt (X1-1.1-S-D / X1-Mini-G1, 2026-07-23)
produced **no data over the RJ45** — see "Field findings" below before wiring anything.

## Session flow

Line: 9600 8N1. Master = PMU address `01 00`; inverters live at `00 <addr>`.

1. **Discovery** — `10 00` broadcast. Only an *unregistered* inverter answers: `10 80`
   from source `00 00` with its **14 raw serial bytes**. A registered inverter ignores
   this (same asymmetry as the sibling protocol).
2. **Address assignment** — `10 01` with the serial echoed byte-exact + 1 address byte
   (reference convention: `0x0A`). The reference sends this frame with **source `00 00`**,
   not the PMU address; we mirror that. Official flow answers `10 81` with `0x06`; the
   reference never waits for it, so the driver treats the ACK as optional and verifies by
   a status query when it is absent.
3. **Poll** — `11 02` → `11 82` status report. Device info: `11 03` → `11 83`.
4. **No RE_REGISTER (`10 04`) in this driver.** The reference never sends it, and the
   deterministic assigned address makes it unnecessary: a cold start against a
   still-registered inverter is resolved by querying `0x0A` directly. Registration is
   established once and kept through timeouts; recovery is a plain offline query
   (sunrise-incident discipline, 2026-07-21).

## One inverter per bridge, for now

The driver declares `supportsMultipleDevices = false`, so a second configured row of it is
refused at boot. That is **caution, not a protocol limit**. The mechanism the sibling EverSolar
driver uses is available here in full: step 1 above is the same broadcast that a registered
inverter ignores, so instances starting in configuration order each register the next
unregistered unit, and each row already carries its own assigned address. Point 4 makes it
safer here than there — with no RE_REGISTER frame, a starting instance cannot tell an
already-polling inverter to forget its address.

What is missing is evidence: this driver has never exchanged a byte with a real inverter (see
the field findings below). Enabling a second instance would build an untested path on top of an
unverified one. Turn it on once a single X1 is confirmed working, and note here what confirmed
it.

## Status report payload (`11 82`)

Lengths per generation: G2 = 50, G1 = 52 (+CT Pgrid), G3 = 56. First 50 bytes are common;
the driver accepts ≥ 50 and decodes only the common prefix. All fields big-endian u16
unless noted.

| Offset | Field | Scale/type |
|---|---|---|
| 0 | temperature | int16, °C |
| 2 | energy today | ×0.1 kWh |
| 4 / 6 | PV1 / PV2 voltage | ×0.1 V |
| 8 / 10 | PV1 / PV2 current | ×0.1 A |
| 12 | AC current | ×0.1 A |
| 14 | AC voltage | ×0.1 V |
| 16 | grid frequency | ×0.01 Hz |
| 18 | AC power | 1 W |
| 20 | (unused) | |
| 22 | energy total | u32 **big-endian**, ×0.1 kWh — endianness UNPROVEN on hardware |
| 26 | runtime | u32 big-endian, hours — same caveat |
| 30 | operating mode | 0 Wait, 1 Check, 2 Normal, 3 Fault, 4 Permanent Fault, 5 Update, 6 Self Test |
| 32–44 | protection thresholds | not decoded (TRACE dump only) |
| 46 | error bitmask | u32 **little-endian** (per the reference — opposite to the rest) |
| 50+ | generation tail | ignored |

DC power is not in the payload; the driver derives it (PV V × I, `derived` flag set).
PV2: the Mini datasheet says one MPPT but the payload carries two field sets — the PV2
channels appear only once PV2 shows real voltage (> 1 V) and then stay.

## Device info payload (`11 83`), 58 bytes

| Offset | Width | Field |
|---|---|---|
| 0 | 1 | device type (raw byte) |
| 1 | 6 | rated power (ASCII) |
| 7 | 5 | firmware version (ASCII) |
| 12 | 14 | module name → model (e.g. "X1-1.1-S-D") |
| 26 | 14 | factory name → manufacturer |
| 40 | 14 | serial number (ASCII) |
| 54 | 4 | rated bus voltage (ASCII) |

Known quirk (reference project): some firmware returns identical serial numbers across
units — do not key multi-device logic on this serial.

## Communication port (RJ45) pinout

The X1 Mini has **no local display**, so all verification happens over the wire or via
SolaX Cloud. The RS485 lines live on the RJ45 COM port. Note that the port carrying the
SolaX Pocket WiFi/LAN/4G stick is **not necessarily the same connector**: on an
X1-1.1-S-D (field session 2026-07-23) the dongle sits on a separate **USB** port and the
RJ45 stays free. Pinout, from the hardware-tested reference (syssi/esphome-solax-x1-mini)
and the official X1 external-communication doc:

| RJ45 pin | Signal      | Standard T568B colour |
|----------|-------------|-----------------------|
| 1        | RefGen      | white/orange          |
| 2        | Com / DRM0  | orange                |
| 3        | GND_COM     | white/green           |
| **4**    | **RS485 A+ (D+)** | **blue**        |
| **5**    | **RS485 B- (D-)** | **white/blue**  |
| 6        | E_Stop      | green                 |
| 7        | GND_COM     | white/brown           |
| 8        | —           | brown                 |

Wire three conductors: **A+ = pin 4 (blue)**, **B- = pin 5 (white/blue)**, **GND = pin 3
or 7**. The RS485 pair is the standard middle (blue) pair, so a cut Ethernet patch cable
is the easiest source. GND is recommended on the X1, not optional folklore: total silence
that does NOT change when A/B are swapped means you are not on pins 4/5 at all (the usual
first-session mistake), not that the polarity is wrong.

**Pin 2 is Com/DRM0** — the inverter's DRM0 curtailment input lives on this same connector.
That is the wire the relay-board actuator (see docs/drm.md) drives; a monitoring RJ45 and a
DRM0 RJ45 can therefore be split out of one connector later.

## Bring-up runbook (first hardware session)

Same script as the other drivers (see docs/growatt-sph-protocol.md for the long form):

1. Flash the combined build; select driver `solax_x1` (or run discovery — note both PMU
   drivers may answer, the margin rule then asks for a manual confirm; pick `solax_x1`).
2. Log level `trace`; watch `/api/v1/logs` for `SOLAX ...` transaction lines and payload
   hex dumps.
3. Wire RS485 to the RJ45 dongle port per the pinout above: A+ = pin 4, B- = pin 5, GND =
   pin 3/7. No reply → first confirm you are on pins 4/5 (swapping A/B does nothing if you
   are not), then swap A/B, then check GND.
4. Verify against SolaX Cloud (the Mini has no local display): AC power, voltage, energy
   today. **First suspects when something is off:** the two u32 endianness assumptions
   (energy total, runtime) and the AC power scale (1 W assumed, not 0.1).
5. Payload length in the trace tells the generation (50/52/56). Record it here.
6. After validation: update the STATUS lines here and in solax_parser.h / solax_driver.h,
   and promote the driver Experimental → Beta.

## Field findings — X1-Mini-G1, 2026-07-23 (unresolved: no data over RJ45)

First on-site attempt against an **X1-1.1-S-D**, which SolaX support identified as an
**X1-Mini-G1**. Result: the bridge transmits byte-perfect discovery
(`AA 55 01 00 00 00 10 00 00 01 10`, matching the reference request exactly) and receives
**zero bytes**, every cycle, for the whole session.

Eliminated, in order:

- **Wiring** — RJ45 plug (not bare wires into the socket), pins 4/5 = A+/B-, GND on 3/7,
  verified by a qualified electrical engineer. Both A/B polarities tried *with GND
  connected* — note that polarity swaps done before GND was attached prove nothing.
- **Bus address** — the `10 00` discovery broadcast is address-agnostic by design: an
  unregistered inverter must answer regardless of its address.
- **Dongle contention** — on this unit the Pocket WiFi sits on a separate **USB** port, so
  it does not occupy the RJ45. Removing it changed nothing.
- **Our transmit path** — `rs485_transport` drives the SP3485 DE/RE from the UART in
  `UART_MODE_RS485_HALF_DUPLEX` (auto-RTS) and blocks on `flush()` until the last bit is
  out. The same code polls a real EverSolar inverter continuously.
- **Modbus RTU as an alternative** — ruled out authoritatively: SolaX support (2026-07-23)
  states Modbus was never implemented for the X1-Mini-G1 ("destijds was er geen marktvraag
  naar Modbus-connectiviteit"), and the product is end-of-life for both hardware and
  software. Do not build a Modbus driver for this generation; it has no Modbus stack to
  talk to. Standard Modbus RTU on SolaX X1 exists only from the Air/Boost/Mini **Gen3/Gen4**
  onwards.

**Remaining hypothesis: on the G1 the PMU serial line runs to the USB dongle port, and the
RJ45 pins 4/5 are not on that bus.** A listener on pins 4/5 hears neither our own polling
nor any reply. The reference project lists Mini G1 as supported over RJ45, so this may be
revision-specific — unconfirmed either way. (Note: this session did **not** establish that
the dongle is actively polling the inverter. It was found in AP mode, i.e. not joined to
any WiFi, so "it reports to SolaX Cloud" was never verified — only that it is powered.)

Two tests would settle it, both with a scope on pins 4/5: (a) with the dongle removed and
the bridge polling, do our own differential bursts appear? (confirms the board drives the
bus — this board is a second, hardware-unproven unit); (b) with the dongle inserted, does
*its* traffic appear on pins 4/5? If it does not, the RJ45 is provably not the PMU bus on
this unit.

## Reading the Pocket WiFi dongle over the network instead (preferred over any hardware tap)

For a G1 whose RS485 stays silent there is a far less invasive path than tapping a serial
line: the SolaX Pocket WiFi/LAN dongle exposes a **local HTTP REST API**. It is reachable on
the dongle's own broadcast SSID (`WiFi_SW<serial>`, open network) at the fixed address
**`http://5.8.8.8/`**. Newer dongle firmware serves this API *only* on that own SSID and no
longer over the LAN it joins; older firmware also answers on the LAN address.

Two request shapes exist depending on firmware age:

- older: `GET http://5.8.8.8/api/realTimeData.htm`
- newer: `POST http://5.8.8.8/` with `optType=ReadRealTimeData&pwd=<dongle serial>`
  (the password is the dongle's "Backup password", visible in SolaX Cloud under the WiFi
  dongle)

Known limits: the local API refreshes roughly every 5 minutes — fine for energy totals,
useless for anything wanting live power. Reference implementation: squishykid/solax, which
is what the built-in Home Assistant "SolaX Power" integration uses.

**Architectural caveat for this bridge:** an ESP32 has a single station radio, so a bridge
that must join the dongle's own AP cannot simultaneously stay on the house WiFi that serves
MQTT/REST/Modbus TCP. That makes an HTTP-polling SolaX driver viable only where the dongle
still answers on the LAN. Where it does not, the answer is that this bridge adds
nothing over polling the dongle directly from Home Assistant — the same reasoning applied
to SolarEdge units that already speak SunSpec Modbus TCP locally.

## Writes in the protocol document (not implemented)

The V1.2 document defines control code `0x12` Write (one 16-bit value per function code, the
inverter answers ACK `0x06` or NACK `0x15`) and `0x13` Execute. The write set is mostly grid
protection settings (voltage and frequency trip limits, reconnect time, power factor and Q(U)
curves), plus function `0x12`, an AC power limit in 1 % steps. Execute `0x14` sets the clock.
Neither has been sent to a real X1, and this driver sends neither: `supportsWrite` is false
and `execute()` returns `Unsupported`. A power-limit path would sit behind the same gates as
the other drivers' writes; the grid-protection settings stay out of reach, as in the EverSolar
[control plan](eversolar-control-plan-2026-11-17.md).

## Export control (future, separate mode — not this driver)

Another route needs no write over this protocol: the inverter's "export control: meter"
mode. The inverter then acts as Modbus RTU **master** polling an SDM230-style meter ~1×/s on
the same RS485 port, and regulates output toward the reported grid power. Implementing that means the bridge emulates the meter (Modbus slave role) and
the RS485 port becomes control-only — monitoring XOR control. Prerequisites before this
runs at anyone's home: verify the inverter's failsafe when the meter goes silent, and a
design round for the new slave role. See the memory/plan notes; reference:
syssi's solax_meter_gateway component.
