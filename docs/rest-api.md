# REST API design

Server: **ESP32Async/ESPAsyncWebServer 3.12.1** (LGPL-3.0) + AsyncTCP 3.6.1.
JSON: ArduinoJson 7.4.3. All handlers are non-blocking and only read a
`shared_ptr<const DeviceState>` snapshot — a slow or failing REST client cannot affect
the RS485 poll.

Versioning is in the path: `/api/v1/`. Breaking changes → `/api/v2/`.

## Endpoints

| Method | Path | Auth | Description |
|---|---|---|---|
| GET | `/api/v1/status` | — | Summary of bridge + device |
| GET | `/api/v1/devices` | — | List device IDs |
| GET | `/api/v1/devices/<id>` | — | Single device |
| GET | `/api/v1/devices/<id>/measurements` | — | All measurements |
| GET | `/api/v1/devices/<id>/capabilities` | — | Capabilities |
| GET | `/api/v1/diagnostics` | — | Diagnostics |
| GET | `/api/v1/logs` | **✔** | The in-memory log ring. Admin-gated because log lines quote configuration |
| GET | `/api/v1/drivers` | — | Registered drivers + descriptors |
| GET | `/api/v1/discovery` | — | The last discovery report |
| GET | `/api/v1/wifi/scan` | **✔** | Networks in range, for the settings page |
| GET | `/api/v1/config` | — | Config **without secrets** |
| PATCH | `/api/v1/config` | **✔** | Change config |
| GET | `/api/v1/config/backup` | **✔** | Download the whole configuration as a file (`?secrets=true` to include passwords) |
| POST | `/api/v1/config/restore` | **✔** | Apply a backup file (`?dry_run=true` to preview only) |
| POST | `/api/v1/actions/undo-restore` | **✔** | Swap the configuration with the one from before the last restore; a second call swaps them back. `?dry_run=true` shows what would change |
| POST | `/api/v1/actions/discover` | **✔** | Start discovery |
| POST | `/api/v1/actions/capture` | **✔** | Record the bus (`?mode=passive\|driver&seconds=&frames=`, plus line settings in `passive`) |
| GET | `/api/v1/capture` | — | The last passive capture, with per-frame hex and checksum verdicts |
| GET | `/api/v1/capture/driver` | — | The last driver capture: the same, plus a direction per frame |
| POST | `/api/v1/actions/read-registers` | **✔** | Read 1–16 Modbus registers once (`?unit=&space=holding\|input&address=&count=`) |
| GET | `/api/v1/registers` | — | The last register read: the request, the result and the raw words |
| POST | `/api/v1/actions/bus-address` | **✔** | Identify a device, move it to another Modbus address, or check that it moved — see [Changing a bus address](#changing-a-bus-address) |
| GET | `/api/v1/bus-address` | — | Which register maps support that, and the last result |
| POST | `/api/v1/actions/driver-query` | **✔** | Run one named READ diagnostic query a driver lists (`?device=&query=`) — see [Driver queries](#driver-queries) |
| GET | `/api/v1/driver-query` | — | The queries each device offers, and the last result as raw hex |
| GET | `/api/v1/fault-frames` | — | The raw frames kept when a device's fault state changed — see [Fault frames](#fault-frames) |
| POST | `/api/v1/actions/poll` | **✔** | Force an immediate poll |
| POST | `/api/v1/actions/reboot` | **✔** | Reboot |
| POST | `/api/v1/actions/clear-coredump` | **✔** | Discard a stored crash dump (404 when there is none) |
| POST | `/api/v1/actions/factory-reset` | **✔** | Erase the stored configuration and return to first-boot setup |
| POST | `/api/v1/devices/<id>/commands` | **✔** | Submit a setpoint for the write queue — see [Commands](#commands) |
| GET | `/api/v1/devices/<id>/commands/<request_id>` | — | What happened to a submitted command |
| POST | `/api/v1/relays/<n>/set?on=true\|false` | **✔** | Switch one relay — relay boards only, see [docs/drm.md](drm.md) |
| POST | `/api/v1/drm/set` | **✔** | Set the DRM curtailment mode — see [docs/drm.md](drm.md) |
| POST | `/api/v1/ota` | **✔** | Firmware upload (`?board=` and `?sha256=` optional; both refuse a mismatch) |
| GET | `/api/v1/events` | — | Server-Sent Events (live updates) |
| POST | `/api/v1/provision` | — | First-boot setup: WiFi + admin password. Open only while no password exists yet — see [Auth](#auth) |
| GET | `/metrics` | — | Prometheus |

Each driver in `/api/v1/drivers` declares its own options, and the web UI renders them
generically from that declaration — a new driver's settings appear with no frontend change.

It also declares `supports_multiple_devices`: whether a second row of that driver can run at
all. A driver that answers `false` polls one device per bridge, and `planDevices()` skips the
second row at boot — after the restart that was performed to apply it. The field exists so a
client can refuse that row while the reader is still looking at the form.
An option is one of three shapes:

| Shape | Declared as | Rendered as | Refused when |
|---|---|---|---|
| Free text | neither bounds nor `allowed_values` | text field | never |
| Enumerated | `allowed_values` | select | not one of them |
| Bounded number | `min_value` / `max_value` | number field with those limits | not a plain whole number, or outside the range |

The bounded shape exists because a driver's own parser is too late to be the only check. An
address outside the protocol's range used to pass config validation — which only length-checks
option strings — get stored, and then fall back to the driver's default at boot with a single
log line — for two of the three drivers; SunSpec's fallback had no log line at all. On a bus of
identical inverters that default is the address the *first* one already uses, so a typo became
an id collision, and the diagnosis pointed at a duplicate address the configuration does not
contain. `PATCH` refuses it now, before the reboot.

"Plain" is strict on purpose: `" 7"`, `"+7"` and `"007"` all parse, and were then stored
verbatim — which is how `007` slipped past a duplicate-address check that compares strings.
They are refused rather than normalised, because silently rewriting what someone typed is the
substitution these bounds exist to remove.

A value **already stored** when the bounds arrived is a different case: it is healed back to the
option's default on the next `PATCH`, exactly as an unrecognised enumerated value is. Validating
the merged configuration without that would have made a pre-existing value refuse every later
save, including ones touching nothing driver-related.

`/api/v1/drivers` is not in the assignment but is needed for the discovery wizard: it
must be able to show the available drivers and their support level without hardcoding
them in the frontend.

The list is fixed when the firmware is built and grows with every profile, so it has its own
bound of 12 KB (`kMaxDriversResponseBytes`) instead of the 8 KB default
(`kMaxResponseBytes`). A build whose list does not fit answers 500 `payload_too_large` rather
than an empty 200; a native test fails 1 KB before that point.

`/status` and `/devices/<id>/measurements` carry a device's whole measurement list and have
16 KB (`kMaxMeasurementResponseBytes`). With every canonical measurement valid they come to about
8.6 KB, past the 8 KB default; a native test fails at three quarters of the bound.

## Commands

`POST /api/v1/devices/<id>/commands` submits one setpoint. It **accepts for a queue** rather than
performing anything: the RS485 task owns the bus and runs the transaction on its next cycle, so
the reply is `202` with a `request_id`, and `GET /api/v1/devices/<id>/commands/<request_id>` says
what became of it.

- One command waits at a time; a second is refused (`a command is already pending`) until the
  bus task has taken the first.
- A command that waits longer than 30 s for the bus (a discovery scan, a capture, a run of
  timeouts) is not sent late: its outcome is `rejected` with a reason starting `expired`. Send it
  again if it still applies.
- The last eight outcomes are kept, so other clients' commands do not erase yours before you
  read it. Reusing a `request_id` is fine: once the new command is queued, the old outcome no
  longer answers for that id.

**No shipped configuration ends in a device being written to**, and the endpoint says so rather
than pretending. Most drivers answer `Unsupported`; the two that do not are listed in
[security.md](security.md#what-can-reach-the-inverter), and both are gated — by an unverified
write row, or by a device property no inverter here has ever satisfied. The layers below are real —
[write-path.md](device-profiles/write-path.md) describes what a profile must declare before a
register is ever written, and `security.read_only_mode` refuses the whole path regardless.

This section previously read "there are **no control endpoints**". That stopped being true when
the queue and its entry points landed; the endpoints exist, they are admin-gated, and they
decline for reasons a caller can act on. Which is a different thing from not existing, and worth
knowing if you are building against this API.

## `GET /api/v1/status`

```json
{
  "bridge": {
    "id": "heliograph-a1b2c3",
    "firmware_version": "0.1.0",
    "uptime_seconds": 86400,
    "wifi_rssi_dbm": -57,
    "wifi_connected": true,
    "mqtt_connected": true,
    "modbus_clients": 2,
    "max_devices": 8,
    "devices_configured": 3,
    "device_problems": ["'modbus_profile' shares the address of a device already added (modbus_profile-2); give them different addresses"]
  },
  "device": {
    "id": "eversolar_legacy-XH300060115506193600V610",
    "driver_id": "eversolar_legacy",
    "support_level": "experimental",
    "manufacturer": "Ever-Solar",
    "model": "TL3000-20",
    "online": true,
    "data_valid": true,
    "data_stale": false,
    "last_successful_poll_seconds_ago": 4
  },
  "measurements": {
    "ac.power.total": { "value": 1842.0, "unit": "W", "valid": true, "stale": false }
  },
  "devices": [
    { "id": "modbus_profile-1", "label": "Schuur", "online": true, "data_valid": true,
      "data_stale": false, "last_successful_poll_seconds_ago": 3, "ac_power_w": 1240.0,
      "last_ac_power_w": 1240.0, "last_energy_today_kwh": 5.25, "last_energy_total_kwh": 24680.0 },
    { "id": "modbus_profile-2", "online": false, "data_valid": false, "data_stale": false,
      "last_successful_poll_seconds_ago": null, "ac_power_w": null, "last_ac_power_w": null,
      "last_energy_today_kwh": null, "last_energy_total_kwh": null }
  ],
  "totals": {
    "devices_polled": 2, "devices_answering": 1,
    "ac_power_w": 1240.0, "ac_power_devices": 1,
    "energy_today_kwh": 5.25, "energy_today_devices": 1,
    "energy_total_kwh": 24680.0, "energy_total_devices": 1
  }
}
```

A measurement whose reading has gone stale (the inverter stopped answering) has `"value": null`,
as everywhere, and also `"last_value"`: what the channel held when the device went quiet. It is
there for a person reading a cumulative counter (energy today, lifetime, operating hours), which
does not stop being true at sunset (`energy.today` is the exception in spirit: it is the last day
the inverter reported, and the web UI says so). It is not a current reading and nothing may be summed or
alerted on it; the key is absent while the reading is fresh, on a channel that never had one, and
after a reboot (the value is not stored). Only REST carries it: MQTT, Modbus and Prometheus keep
dropping a stale reading.

`label` is the name an operator gave the device on the settings page. It is **optional and
additional**: absent when nothing was set, and never a replacement for `id`. `id` is the key —
it addresses `/api/v1/devices/<id>`, the MQTT topic tree and the Modbus unit mapping — so a
client that followed the label would 404 the first time somebody renamed an inverter. Show the
label, address by the id. Renaming is safe precisely because nothing keys on it.

`device` and `measurements` describe the **first** device and always will — that is what existing
clients read; `devices[0]` is built from the same snapshot, so the two cannot contradict each
other within one response. `devices` and `totals` cover every **started** device, and are what
anything presenting itself as the bridge's health must use. Compare them against
`devices_configured`, not against each other: a device that failed to start has no row at all,
and the built-in web UI counts it as not reporting rather than leaving it out of the question.

Six rules, all of which exist because the alternative reads as a fact:

- **A reading counts only while it is valid and fresh.** When a device goes offline the firmware
  marks its measurements stale but keeps them *valid*, so a summary that checked validity alone
  kept a dead inverter's last daylight value in the household total until the next reboot. Both
  `devices[].ac_power_w` and the sums go `null` instead; `last_successful_poll_seconds_ago` is
  what the reading has been replaced by.
- **`devices[].last_ac_power_w` is not a live value.** It is the last AC power the device
  reported, kept after it stops answering (`null` until the first reading, and again after a
  reboot), and it is never summed. It exists to tell an inverter that went quiet at dusk near
  0 W — asleep — from one that went quiet at full output, which is a fault. The web UI shows the
  first in grey, but only in the evening and the night (quiet since after 15:00, until 10:00 the
  next morning), and the second in red at any hour.
- **`devices[].last_energy_today_kwh` / `last_energy_total_kwh`** are the same kind of field for
  the two energy counters: the last value, kept while the device is quiet, `null` until the first
  reading and after a reboot, and never in `totals`. Counters stay true while an inverter sleeps,
  so a client can show them on a quiet inverter's row, marked as last known. `last_energy_today_kwh`
  is the day of the last reply, which after midnight is not today.
- **`devices_answering`** counts devices that are online, hold valid data and are not stale.
  Started is not answering (see below), and neither is a device whose reading has aged out.
- **A sum is `null` when no device reported the channel**, never `0`.
- **Every sum carries its own count** (`ac_power_devices` and friends). A total over two of three
  inverters is indistinguishable from a total over three that had a bad afternoon; the count is
  the difference. A device that reports no value at all does not contribute a zero to the sum.

Per-device rows use `null` for an absent reading for the same reason: "reports no power" and
"reports 0 W" are different answers.

Overnight, therefore, every sum is `null` with a count of `0` — the bridge reports that it does
not know, not that the sun produced 0 W and not yesterday's last reading.

## Error format

Uniform, for every error:

```json
{
  "error": {
    "code": "device_not_found",
    "message": "No device with id 'foo'",
    "request_id": "a3f1"
  }
}
```

| HTTP | When |
|---|---|
| 400 | Invalid JSON, unknown config field, value out of range, or a configuration too large to store |
| 401 | Auth missing/incorrect on a secured endpoint |
| 403 | `cross_site`: a browser sent a write from another site's page (see [Auth](#auth)); `portal_only`: a setup-only route outside setup |
| 404 | Unknown device or path |
| 409 | Discovery already in progress; RS485 bus busy |
| 413 | Body > 4 KB (8 KB on `/config/restore`, which carries a whole configuration) |
| 429 | `auth_locked`: too many wrong admin passwords — five in a row from one address (30 s, doubling up to 15 min), or twenty a minute from everyone (60 s); the right password is refused too until it ends. `rate_limited`: rate limit — 1 req/s, shared across **every** write-ish route: `/actions/*`, `POST /devices/<id>/commands`, `POST /relays/<n>/set` and `POST /drm/set`. One limiter, not one per path |
| 500 | The bridge could not produce the answer: a response that does not fit its bound or could not be allocated (`payload_too_large`), or a save, backup, restore preview, reset or relay action that failed |
| 503 | No valid data yet (cold start) |

Never an HTTP 200 with an error message in the body.

## Secrets

`GET /api/v1/config` **never** returns credential material. Not masked-but-present, but
omitted, with a boolean indicator. This covers every password **and both usernames** — a
username is half of a login pair, so it is treated like the password it accompanies.
Non-credential config (SSID, broker host, topics) stays readable; the UI needs it and it is
not a secret.

`security.admin_username` has no `*_set` companion because it can never be unset: validation
requires it to be non-empty, so the flag would be a constant `true`. Clients that need to
authenticate must ask the user for it rather than read it back; the factory value is `admin`.

```json
{
  "wifi":  { "ssid": "thuis", "password_set": true,
             "ip": "", "gateway": "", "subnet": "", "dns1": "", "dns2": "" },
  "mqtt":  { "host": "10.0.0.5", "port": 1883, "username_set": true, "password_set": true },
  "modbus": { "enabled": true, "port": 502, "unit_id": 1, "max_clients": 4,
              "idle_timeout_seconds": 20, "write_enabled": false },
  "polling": { "interval_seconds": 10 },
  "serial": { "override": false, "baud_rate": 9600, "parity": "none",
              "data_bits": 8, "stop_bits": 1 },
  "security": { "password_set": true, "read_only_mode": false },
  "driver": { "id": "eversolar_legacy", "label": "Schuur" },
  "logging": { "level": "info" }
}
```

## Addressing

`wifi.ip` empty means DHCP, and that is the whole switch — there is no separate enable flag.
Setting it makes the other four fields meaningful; clearing it must clear them too, or the
`PATCH` is refused rather than storing a half-configuration that reads as if it were in effect.

`GET /api/v1/status` reports both `bridge.ip_mode` (`"dhcp"` or `"static"` — how the address was
**asked for**) and `bridge.ip_address` (what the interface **ended up with**, absent while none
has been assigned). They are separate on purpose: on a bridge whose static address the driver
refused, they disagree, and that disagreement is the only visible sign of it.

Changing any addressing field needs a restart, like the rest of the network settings.

**A wrong static address does not fail loudly.** The association still succeeds — WiFi is layer 2
and addressing is layer 3 — so the bridge joins the network and is simply unreachable. `PATCH`
therefore refuses everything it can see from here: anything that is not four decimal octets, a
mask with a hole in it or not starting at 255, an address naming the network or the broadcast, a
gateway outside the subnet or equal to our own, and leftover fields after the address was
cleared. Two more rules exist because their failure is silent rather than loud:

- a static address with **no DNS server** while an NTP server or MQTT broker is configured by
  name — the stack would resolve nothing, the clock would never sync, and nothing would say so
- a static address with NTP enabled and **no `ntp.server`**, even with `ntp.use_dhcp` on: there
  is no lease to provide one

What no check can know is whether the address is already taken, or whether the gateway answers.
The setup portal only returns when association fails, so it does not come back for a wrong address.
If a bridge does go missing, hold BOOT for five seconds to factory-reset and start again from the
setup portal ([hardware.md](hardware.md#recovery--hold-boot-to-factory-reset)). That erases every
setting, so download a backup with passwords (`GET /api/v1/config/backup?secrets=true`) before
switching to a static address.

`PATCH` accepts `"password": "..."` / `"username": "..."` to set either. An omitted field stays
unchanged. Credentials never appear in logs, in SSE, in MQTT, or in Prometheus.

**`null` clears a password, but not a username.** Passwords go through `patchSecret`, which
distinguishes an absent key from an explicit `null` and clears on the latter. Usernames go
through `patchString`, where `null` is indistinguishable from absent and therefore does
nothing — `PATCH {"mqtt":{"username":null}}` returns `200` and leaves the stored value in place.
Send `""` to clear the MQTT username. `security.admin_username` cannot be cleared at all:
`validate()` refuses an empty one.

`devices_configured` is how many devices the **current** configuration asks for; `devices_started`
is how many the firmware built at the last boot. They differ both when something failed and in
the window between saving a new device and restarting. `device_problems` says why for each
missing one — the same sentences the boot log carries, each naming the configuration row
("device 3"), because several rows normally share one driver id. The array is always present,
empty when there is nothing to report, so "no problems" cannot be mistaken for "this firmware
does not report them".

**Started is not answering.** A driver whose `begin()` succeeded counts as started whether or
not the inverter has ever replied — with A and B swapped it never will. Per device,
`/api/v1/devices/<id>` carries `online`, `data_valid`, `data_stale`,
`consecutive_poll_failures` and `last_successful_poll_seconds_ago` (`null` when it has never
answered, which is a different thing from `0`). `GET /api/v1/diagnostics` carries the bridge-wide
`last_successful_poll_ms`: uptime milliseconds at the last successful poll of any device, `null`
before the first.

`GET /api/v1/status` answers **200 even when nothing is polling**, with an empty device object.
That is the case where these fields matter most, and refusing the payload for lack of a device
to describe hid the explanation behind a "cannot reach the bridge" error.

## `additional_devices` — more than one inverter on the bus

`driver` is device 1. `additional_devices` is a list of devices 2..N, in poll order, each
`{ "driver_id": "...", "options": { ... } }`. Up to eight devices in total. Empty on every
single-inverter install.

```json
{ "additional_devices": [ { "driver_id": "modbus_profile", "options": { "unit_id": "2" } } ] }
```

The mock driver takes the same `unit_id`, so a fleet can be simulated without hardware — each
instance gets its own device id, topic subtree and Modbus unit, and its solar curve is staggered
so the instances do not all report the same value at once:

```json
{ "driver": { "id": "mock_inverter", "options": { "unit_id": "1" } },
  "additional_devices": [ { "driver_id": "mock_inverter", "options": { "unit_id": "2" } },
                          { "driver_id": "mock_inverter", "options": { "unit_id": "3" } } ] }
```

Sending the array **replaces** it; omitting it leaves it alone. There is no per-element patch:
the list has no stable key to merge on, and an index the caller believes is element 2 may not be
after someone else's edit. `driver_id` may not be empty — for `driver` an empty id means "pick
the highest-priority driver compiled in", but for an extra device it would be a poll slot that
can never be filled.

Adding, removing or retuning a device needs a restart: the drivers and their poll contexts are
built once, at boot.

**Every output carries every device**, each with its own dimension: REST keys them by device id,
MQTT/Home Assistant by topic subtree, **Modbus TCP by unit id** (`modbus.unit_id` plus the index,
same order as `/api/v1/devices`) and **Prometheus by a `device` label**. See
`docs/modbus-register-map.md` and `docs/prometheus.md`; `docs/architecture.md` has the table of
what each one did about backwards compatibility.

## Discovery: what each mode actually probes

| | Serial profiles | Bus addresses | Probes, drivers in this build |
|---|---|---|---|
| **Quick** | the driver's first recommended profile | none — the driver's own default, with no option set | 5, ≈ 8 s |
| **Extended** | all of them, stopping at the first profile that answers | the driver's default, then **1–9** and **247** | up to 52, ≈ 60 s |

Quick mode's cost is unchanged — one probe per driver — because it is the mode that runs by
default, sometimes on a bus that is already in service. It also passes **no options at all**, so
a quick candidate never claims an address it did not discover: the wizard prefers a discovered
address over the stored configuration, and a candidate carrying the driver's default would have
quietly proposed unit id 1 to a bridge configured at 7.

The extended numbers are the worst case, on a bus where nothing answers: 20 probes each for the
two Modbus drivers (2 profiles × 10 addresses) at a second of response timeout, 10 for the MaxTalk
driver at 1.5 seconds, and one for each of the two PMU drivers. Polling is stopped for the whole run. On a bus with devices it is much
faster — the profile is settled at the first address that answers and the rest are probed at
known-good line settings.

Extended sweeps addresses because a chain of identical inverters is the case the wizard was
worst at: only the unit at the default address could ever be a candidate, and the address is
exactly the field a typo makes invisible. Each candidate carries the `options` it answered at
and an `address`, and the report carries `swept_addresses` — so "nothing else answered" can be
told apart from "nothing else was asked". A device parked at any other address is still configured by
hand; the wizard says which addresses it tried rather than implying the bus is empty.

Why not all of 1–247: the bridge polls at most eight devices, and a new inverter usually arrives on
address 1 while the others sit at 2 and up. 247 is there because some devices ship on it. The full
range would be over 1200 probes, more than 20 minutes on a silent bus with polling stopped. A driver's own
default is included on top of the range, as long as the driver would accept it.

**Only an address the device already has is swept.** A driver names it (`addressOptionKey`), and
naming it is a claim about what the option means, not just where it lives. SolaX's `address` is
the address the bridge *hands out* at registration, so it is deliberately not named: sweeping it
would assign a string of addresses in a row and leave the inverter on the last one while the report
described the first. A driver that names nothing, or names an option that is not a declared
numeric one, is probed once.

**Traffic without a device is reported, not discarded.** `unidentified_addresses` lists any
address where bytes came back that identified nothing — which on a chain of identical inverters
is what two units left on the same unit id look like: their replies collide into a failed
checksum. That is the one fault a sweep can diagnose that nothing else can, and when it is all
there is, the report says so instead of blaming the wiring.

`candidates` is capped at ten, lowest scores dropped first, with `candidates_omitted` saying how
many. Twenty candidates at half a kilobyte each would exceed the 8 KB response bound, and a
refused body reads to the wizard as "nothing answered" after a minute of probing.

Two consequences worth knowing:

- **One driver can now produce several candidates**, one per device. The "too close to call"
  rule only compares *different* drivers: three inverters of the same make are not ambiguous
  about which protocol they speak, and treating them as such would have made the sweep defeat
  auto-selection on exactly the bus it was built for. The wizard still configures one device and
  says how many answered.
- **The same serial number at two addresses is reported once**, at the lower address, with the
  other recorded in its evidence. That is one inverter mid-reconfiguration, and configuring it
  twice would collide at boot.

A full extended sweep on a silent bus is dozens of response timeouts back to back, all with
polling stopped. It is a user-requested operation and it is slow; the task watchdog is fed per
probe rather than per run. Note that the "stop at the first profile that answers" saving only
applies to a driver that *does* answer — for every driver that finds nothing, profiles and
addresses multiply in full, and that is where the bulk of the time on a mixed bus goes.

## `serial` — overriding the line the driver picks

Every driver advertises the serial profiles plausible for its protocol and configures the first
one in `begin()`. `serial.override` replaces that choice, and it exists for one case:
**extended** discovery tries all of a driver's profiles (quick mode only tries the first), so a
device can be found at a profile the driver does not lead with. Saving the driver alone then
meant the next boot went back to the driver's default and the identified inverter fell silent.

`override: false` (the default) means the driver decides — leave it there unless something is
actually wrong. When it is on, the settings are applied immediately after `begin()` — at boot
and again after any discovery run, since discovery reconfigures the line per candidate and
`begin()` then puts it back on the driver's own choice. So the override wins over both the
driver's default and a device profile's own `[serial]` block.

Switching `driver.id` in a request that does **not** itself carry a `serial` block turns the
override off. It was derived from one driver's profile sweep; carried across to another it
forces line settings that were never measured against it. The numbers are kept, so turning it
back on does not mean retyping them.

Bounds when the override is on: `baud_rate` 1200–115200, `data_bits` **8 only**, `stop_bits` 1
or 2, `parity` one of `none` / `even` / `odd`. An unrecognised parity is a `400`, not a silent
fall back to `none`. 7-bit framing is refused rather than accepted: the transport maps a profile
onto the ESP32's `SERIAL_*` constants and handles only the 8-bit ones, so a 7 would land on
`SERIAL_8N1` — losing the parity too — while still reporting success.

There is no `response_timeout_ms` here. Read deadlines are per-driver compile-time constants;
a field on this object would have been a knob that changed nothing.

While the override is off these fields are stored but not validated — they configure nothing.

## Capturing the bus

Two modes, and which one you want depends on a single question: **does this build already have a
driver for the device?**

| | `mode=passive` (default) | `mode=driver` |
|---|---|---|
| For | a device nothing here can identify | a driver we ship, checked against its protocol document |
| The bridge | says nothing for the whole window | polls exactly as normal |
| Polling | stops | continues — that traffic *is* the recording |
| Line settings | you supply them; a wrong guess shows as bytes with no valid checksums | taken from the driver, and refused if you send them |
| Frames cut on | silence (Modbus t3.5) | direction change, then silence |
| Report | `GET /api/v1/capture` | `GET /api/v1/capture/driver` |

Point `passive` at an inverter that already works and it records **nothing** — the driver that
would produce the traffic is the thing it pauses. That is not a bug in it; it is why `driver`
exists.

### `POST /api/v1/actions/capture`

Contributor-facing; [docs/adding-a-device.md](adding-a-device.md#6-capturing-the-bus)
is the guide, this is the wire contract.

| Parameter | Default | Range | Modes |
|---|---|---|---|
| `mode` | `passive` | `passive`, `driver` | both |
| `seconds` | 30 | 1–300 | both |
| `frames` | 64 | 1–256 (`passive`), **1–128** (`driver`) | both |
| `baud` | 9600 | 300–921600 | `passive` only |
| `parity` | `none` | `none`, `even`, `odd` | `passive` only |
| `data_bits` | 8 | 5–8 | `passive` only |
| `stop_bits` | 1 | 1–2 | `passive` only |

The four line parameters are **rejected with 400** in `mode=driver` rather than ignored. There is
a working driver, so the line is a fact about the bridge; accepting a baud rate and then
recording at a different one would put a number in the report the capture never ran at.

`frames` is capped lower in `mode=driver` — 128 rather than 256 — and refused rather than
clamped. Each record there carries a direction and a cut reason, and above roughly 160 records
the report no longer fits the response bound: the capture would complete, spend real bus time,
and then only ever answer 500. Measured worst case at the ceiling is 56 KB of a 64 KB bound.

`mode` is optional and defaults to `passive`, so every existing caller keeps its meaning.

202 on acceptance; **409** when a capture or a discovery run is already using the bus. The guard
is symmetric — `/actions/discover` refuses while a capture is pending or running too. It has to
be: rs485Task checks discovery first, so a discovery accepted alongside a pending capture would
jump the queue and the capture would then record the tail of the probe run.

### `GET /api/v1/capture`

The **passive** report. In that mode the capture runs on the task that owns the bus, **instead
of** that cycle's poll — the same handover discovery uses. That is the concurrency answer: there
is no iteration in which the bus is being listened to and polled, so the two cannot interleave,
and the bridge transmits nothing for the whole window. None of that is true of `mode=driver`,
which arms a recorder and lets the poll continue; see its own section below.

Poll it for progress:

```json
{
  "status": "done",
  "line": { "baud_rate": 9600, "parity": "none", "data_bits": 8, "stop_bits": 1,
            "idle_gap_ms": 4 },
  "requested_seconds": 30, "max_frames": 64, "elapsed_ms": 30012,
  "summary": { "frames": 12, "bytes": 143, "modbus_crc_ok": 12, "aa55_frames_ok": 0,
               "truncated": false },
  "frames": [
    { "offset_ms": 0, "gap_before_ms": 0, "length": 8, "modbus_crc_ok": true,
      "aa55_ok": false, "hex": "01 03 00 00 00 0A C5 CD" }
  ]
}
```

**`summary.modbus_crc_ok` is the number to read first.** A capture at the wrong baud rate
produces plenty of bytes and zero valid checksums, and without that count the operator
concludes the device is mute when it is merely being listened to at the wrong speed.

The line settings are echoed in full because on an unidentified device they are a *guess*, and
every number in the report is only meaningful against the guess that produced it.

Frames are cut on `idle_gap_ms` of silence, derived from the baud rate (Modbus t3.5) and
floored at 2 ms. Above 19200 the true gap is finer than the read loop can resolve, so adjacent
frames may merge into one record — the byte stream stays complete and ordered, only the cut
points are approximate. Stated here rather than left to be discovered from confusing output.

### `GET /api/v1/capture/driver`

The driver-mode report. A separate document, not the same one with extra fields:

```json
{
  "status": "done",
  "line": { "baud_rate": 9600, "parity": "none", "data_bits": 8, "stop_bits": 1,
            "idle_gap_ms": 4 },
  "requested_seconds": 30, "max_frames": 64, "elapsed_ms": 30004,
  "summary": { "frames": 14, "bytes": 182, "sent": 7, "received": 7,
               "modbus_crc_ok": 14, "aa55_frames_ok": 0, "truncated": false },
  "frames": [
    { "direction": "tx", "offset_ms": 12, "gap_before_ms": 12, "length": 8,
      "modbus_crc_ok": true, "aa55_ok": false, "cut_by": "direction_change",
      "hex": "01 03 00 00 00 0A C5 CD" },
    { "direction": "rx", "offset_ms": 54, "gap_before_ms": 42, "length": 25,
      "modbus_crc_ok": true, "aa55_ok": false, "cut_by": "idle_gap",
      "hex": "01 03 14 ..." }
  ]
}
```

**`summary.sent` against `summary.received` is the pair to read first.** Requests with no
replies means the bridge is talking and the device is not answering — a diagnosis the passive
mode cannot reach, because there the bridge is the silent one and a dead bus looks identical to
a quiet one.

`gap_before_ms` on an `rx` frame is the device's **response time**. That is what a driver's read
timeout has to cover, and the number to look at when an inverter answers reliably by hand and
intermittently in service.

`cut_by` says which rule ended each record:

| Value | Meaning |
|---|---|
| `direction_change` | the conversation turned around — exact at any baud rate |
| `idle_gap` | silence, same rule the passive mode uses throughout |
| `byte_cap` | the record hit its byte bound and was split — **a cut the protocol did not make**, so the halves may belong together. Recording continues |
| `capture_full` | the capture's total byte budget ran out here. Also not a protocol boundary, and unlike `byte_cap` **nothing further was recorded**, however much of the window was left |
| `window_end` | the window closed with this record still open |

Only `direction_change` and `idle_gap` mean "these bytes are one frame". Because the direction
boundary is exact, this mode does **not** carry the passive mode's approximation above 19200
baud.

While a driver capture runs, the report carries `status` and `elapsed_ms` but **no frames** — the
bus task is still appending to them. Poll until `status` is `done`.

Traffic that arrives after the window closes is not recorded. Unlike the passive mode, this one
cannot stop the traffic when its deadline passes; it can only be unhooked on the bus task's next
visit, so the recorder itself refuses late bytes rather than quietly swallowing the poll that
straddles the deadline.

The report is bounded at 64 KB and the capture stops when full rather than dropping the oldest:
for a handshake the interesting part is at the beginning, and a ring buffer would reliably
discard exactly that. `summary.truncated` says which happened.

## Reading registers

For working out a register map without a rebuild per guess. The web UI has it on the Health
tab as **Read registers**.

```bash
curl -X POST -u admin \
  "http://bridge/api/v1/actions/read-registers?unit=1&space=holding&address=500&count=2"
curl http://bridge/api/v1/registers
```

```json
{"status": "done", "unit": 1, "space": "holding", "address": 500,
 "count": 2, "result": "ok", "values": [2, 0]}
```

- **Read-only.** The bridge sends function 0x03 or 0x04 and nothing else, so
  `security.read_only_mode` does not apply.
- **One read in place of one poll**, on the line settings the bridge is already using.
  A second request while one waits gets 409, as does a request while discovery or a
  capture has the bus.
- **Modbus buses only.** When the configured inverter speaks something else — the
  EverSolar/Zeversolar or SolaX registration protocol, or MaxTalk — the request is refused with 409
  `not_modbus` instead of putting Modbus frames on its line. With no driver configured at all
  the read is allowed: that is how a map for an unsupported device gets worked out.
- `result` is `ok`, `timeout`, `exception` (with `exception_code`), `crc`, `protocol` or
  `transport_error`. `values` holds raw 16-bit words, only when `result` is `ok`.
- `unit` 1–247 (default 1), `space` defaults to `holding`, `count` 1–16 (default 1).
  `address` is required and must be plain digits.

## Changing a bus address

Inverters usually leave the factory on Modbus address 1, so several on one bus need new addresses.
This endpoint does it for a register map that has a
[`[bus_address]`](device-profiles/schema.md#bus_address--optional-changing-the-devices-own-address)
section; the GET lists those under `profiles`. **No map's address register has been confirmed on
hardware yet** (`"verified": false`).

The web UI does all of this step by step, and stores the new address too: *Find inverters* → *Set up
a chain* for new inverters, and *Change bus address* on the card of a configured one.

Connect **one** new inverter at a time, and finish it (`moved`) before connecting the next. The
checks below usually notice a second inverter on the same address, but cannot promise it, and an
inverter that is switched off is silent at an address it still owns.
Give each an address from 2 up, and address 1 stays free for the next one, so nothing has to be
unplugged.

```bash
# 1. Who is at address 1?
curl -X POST -u admin \
  "http://bridge/api/v1/actions/bus-address?action=identify&profile=mic_tl_x&from=1"
curl http://bridge/api/v1/bus-address      # "result": "identified", "serial": "..."
                                           # compare it with the sticker on the inverter

# 2. Move that inverter, and no other, to address 2
curl -X POST -u admin \
  "http://bridge/api/v1/actions/bus-address?action=change&profile=mic_tl_x&from=1&to=2&serial=<serial>&allow_unverified=true"
curl http://bridge/api/v1/bus-address      # "result": "moved"
```

```json
{"status": "done", "profiles": [{"id": "mic_tl_x", "display_name": "...", "verified": false}],
 "action": "change", "profile": "mic_tl_x", "from": 1, "to": 2, "expected_serial": "...",
 "result": "moved", "written": true, "serial": "..."}
```

- **`change` writes**, so it needs `security.read_only_mode` off (403 `read_only_mode`). It does
  not need `control.inverter_writes_enabled`, which is for setpoints. On a register that is not
  verified it also needs `allow_unverified=true` (403 `unverified_register`). `identify` and
  `verify` only read. MQTT and Home Assistant cannot reach any of this.
- Before writing, the bridge reads the serial number twice at `from`, compares it with `serial`,
  and checks twice that `to` is silent. It waits a second before each request, so a `change` takes
  10 to 15 seconds, and up to a minute when the inverter does not answer. A `to` that belongs to a configured inverter is refused
  with 409 `address_configured`, even when that inverter is asleep. So is an address the bridge
  still polls because it has not restarted since the configuration changed.
  After writing it looks at both addresses. It never sends
  the write a second time by itself.
- **The configuration does not change.** A configured inverter that moves is still polled at its
  old address until you change its `unit_id` and restart.
- `from` defaults to 1; `from` and `to` are 1–247. One request at a time, in place of a poll: 409
  `bus_busy` while anything else holds the bus, 409 `not_modbus` when a configured inverter does
  not speak Modbus, 404 `unsupported_profile` for a map without the section.
- `written` says whether the device was told to move. When it is true and `result` is not `moved`,
  the address is uncertain: run `verify` before doing anything else.

| `result` | Meaning |
|---|---|
| `identified` | `serial` is the device at `from` |
| `moved` | The same serial number answers at `to`, and `from` is silent |
| `not_applied` | Still at `from`. It may need a power cycle: do that, then run `verify` with the same `from`, `to` and `serial` |
| `no_answer` | Nothing answers where the device should be |
| `unstable` | Garbled or changing replies: probably two devices on this address, or a bad cable |
| `no_serial` | It answers, but gives no usable serial number |
| `serial_mismatch` | Another device than the one you named; `serial` says which |
| `target_in_use` | Something answers at `to` |
| `refused` | The device rejected the write |
| `conflict` | Both addresses answer, or one gives a garbled or unexpected reply |
| `read_only_mode` | Control was switched off while the request waited |
| `transport_error` | The bridge could not use the bus |

## Fault frames

`GET /api/v1/fault-frames` returns the raw frames a driver kept when a device's fault state
changed, oldest first. It is a read of RAM: no bus traffic, no auth beyond what
`/api/v1/driver-query` has.

```json
{"capacity": 8, "records": [
  {"time": "2026-11-18 14:03:22", "uptime_s": 52311, "device": "...",
   "reason": "status_changed", "status_code": 2,
   "frame": "AA 55 00 10 01 00 11 82 2C ...", "truncated": false,
   "decoded_unverified": [{"name": "grid_voltage_at_fault", "value": 265.0, "unit": "V"}]}
]}
```

- `reason` is `baseline` (the error words the driver compares against), `status_changed` (the
  status word moved into a state that is not normal, an unknown value included, or back out of
  one) or `error_words_changed`. One record per frame: when the status and the error words move
  in the same reply, that is one `status_changed` record.
- A `baseline` or `error_words_changed` record is stored **once**: it is skipped while the ring
  already holds a frame of the same device with the same status code and error words. A restart
  learns its baseline again, and a device can show the same change every day, and neither may
  push a fault frame out. So these records say that a state was seen, not how often; the
  measurement `inverter.error_words_changed` follows every occurrence. A `status_changed`
  record is always stored.
- `frame` is every byte the line delivered for that poll, as it came, so it may start with an
  echo of the bridge's own request. Capped at 80 bytes; `truncated` says when it was cut.
- `decoded_unverified` is **only a reading aid**: values read out of the frame with the vendor
  document's scaling, never checked against a faulted unit, and left out when the frame holds
  nothing the driver can read or the device is no longer configured. A raw filler word
  (`0xFFFF`) is omitted, not scaled. The frame is the record.
- `time` is the bridge's local time as `YYYY-MM-DD HH:MM:SS`, with no offset, and `null` when
  the clock was not synced; `uptime_s` is always there.
- The ring holds 8 records in RTC memory: it survives a software reset, an OTA restart and a
  panic, **not** a power loss. A device that flaps in and out of a fault on every poll can
  still push older records out.
- 404 `no_fault_frames` on a build without the log; 500 `payload_too_large` if the list would
  exceed its bound.

## Device status

`GET /api/v1/status` and the MQTT state topic carry `status_code`, `status_text`, `error_code`
and `error_raw`, each `null` when the driver does not report it or the reading is stale.
`error_raw` is a driver-formatted string of undecoded vendor error words (`"FF00 0000"` for an
EverSolar), separate from `error_code`, whose `0` means "healthy". It is additive: a key
consumers of the older payload do not read.

## Driver queries

Some drivers list named READ queries the poll loop never sends, for working out what a device
supports. Today only the EverSolar/Zeversolar driver does: `read_description`,
`rw_description`, `set_info` and `versions` (function codes `11 00`, `11 01`, `11 04`, `11 42`).

```bash
curl -X POST -u admin \
  "http://bridge/api/v1/actions/driver-query?device=<id>&query=versions"
curl http://bridge/api/v1/driver-query
```

```json
{"status": "done", "devices": [{"id": "...", "queries": [{"name": "versions", "description": "..."}]}],
 "device": "...", "query": "versions", "result": "ok",
 "tx": "AA 55 01 00 00 10 11 42 00 01 63", "rx": "AA 55 ...", "payload": "..."}
```

- **Reads only**, so `security.read_only_mode` does not apply. The list is the whole
  vocabulary: the endpoint takes no data to send, only a device id and a name from that list.
- **One query in place of one poll**, once, with no retry. The POST answers
  `202 {"status":"accepted"}`; read the result with the GET. 409 `bus_busy` while another query,
  a register read, a passive capture, a driver capture or a discovery run holds the bus; 404
  `unknown_device` or `unknown_query` for an id or name the bridge does not offer; 404
  `no_driver_query` on a build without queries. The GET answers 500 `payload_too_large` if the
  report would exceed its bound.
- `devices` in the GET lists every configured device whose driver offers queries, so a client
  can discover the names.
- `result` is `ok`, `timeout` (nothing came back but, at most, an echo of our own request),
  `unexpected_frame` (no accepted reply, but other bytes arrived: read `rx`), `checksum_error`,
  `invalid_frame`, `transport_error` (the bus lock or the write failed), `not_registered` (the
  device has no usable address right now, nothing was sent) or `unknown_query`. `unknown_device` appears only if a device disappeared
  between the POST's validation and the run.
- `tx` is the whole request frame, absent when it was not (fully) sent. `rx` is **every byte the
  line delivered** during the exchange, unparsed and capped at two frames: the reply, but also an
  echo of our own request or a frame with an unexpected function code. It is **absent**, not
  empty, when the line stayed silent. `payload` is the accepted reply's data bytes and is present
  only with `ok`.
- Query timeouts and checksum errors are **not** counted in the device's bus-error metrics: a
  query the device does not know times out by design, and that says nothing about the cabling.
- Raw hex only. The payload formats are not confirmed, so nothing is decoded.

## Applying changes: `reboot_required`

Most settings — WiFi, MQTT, Modbus, the polling interval, the driver, NTP, the RS485 line
override — are read once at boot, so a `PATCH` stores them but they take effect only after a
restart. A few
(`bridge_name`, `relays.*`, `control.*`, `security.*`, `logging.level`) are applied live.

The `PATCH /api/v1/config` response therefore carries a top-level `reboot_required` boolean so
a client knows whether to call `POST /api/v1/actions/reboot`:

```json
{ "version": 1, "wifi": { ... }, ..., "reboot_required": true }
```

`GET` does not include the field (nothing was changed).

If the bridge cannot render the document after a save that succeeded, it still answers 200, with
only the flag, true or false: `{ "reboot_required": true }`. The change is stored; read it back
with `GET`. An error status there would report a failure that did not happen.

The stored configuration is bounded as a whole, at 3900 bytes including the credentials. Each
field has its own limit, but their sum has none: eight devices with labels in multi-byte
characters and every text field full add up to more. A save that would exceed the bound, whether
a `PATCH`, a restore or the first-time setup, is refused with `400 invalid_config` and a message
giving both numbers; nothing is stored.

## Backup and restore

The backup file is a thin envelope around the exact document the bridge stores in NVS. That
matters more than it sounds: the field list has one point of truth, so a setting added in a
later firmware lands in the backup without anyone remembering to add it, and reading a file
back reuses the same parser the bootloader uses — including its migration chain, so a backup
taken on an older firmware is upgraded on the way in.

```json
{
  "format": "heliograph-config-backup",
  "format_version": 1,
  "firmware_version": "0.13.2",
  "exported_at": "2026-07-26T12:00:00Z",
  "includes_secrets": false,
  "bridge_name": "Shed bridge",
  "config": { "version": 1, "wifi": { "ssid": "HomeNet", "hostname": "shed" }, "...": "..." }
}
```

`format_version` versions the envelope; `config.version` versions the configuration inside it,
and the two are checked separately. A file from a newer firmware is **refused**, not
reinterpreted — the same rule NVS loading follows, and for the same reason: a half-understood
configuration looks plausible.

### Secrets are opt-out by default

`GET /api/v1/config/backup` omits every password. `?secrets=true` includes them, in plain text.

What makes the redacted file usable rather than merely safe is the merge rule: **an absent
password means "keep the one the bridge already has"**. So a redacted backup restored onto a
running bridge is complete. Only a factory-fresh board has nothing to inherit — and a restore
that would leave such a board with no admin password is refused outright (`password_required`),
because the alternative is a bridge on your WiFi that nobody can change and only a five-second
BOOT hold can recover.

A password that is *present but empty* is applied. That is a deliberately empty credential (an
open WiFi network), not a redaction, and the two are told apart by whether the key exists.

### Preview, then apply

`POST /api/v1/config/restore?dry_run=true` returns what would change and applies nothing:

```json
{
  "backup": { "format_version": 1, "firmware_version": "0.13.2",
              "exported_at": "2026-07-26T12:00:00Z", "includes_secrets": false },
  "change_count": 2,
  "reboot_required": true,
  "rollback_exists": true,
  "changes": [
    { "field": "mqtt.host", "before": "old.broker", "after": "new.broker" },
    { "field": "polling.interval_seconds", "before": "10", "after": "30" }
  ]
}
```

The diff is computed against the **merged result**, not against the file, so it tells the truth
about a redacted backup: those credentials show as unchanged, because leaving them alone is
what applying it will do. Password values never appear — any key named `password` or ending in
`_password` renders as `(set)` / `(not set)`, as a rule rather than a list, so a credential
added later is redacted before anyone has to remember it should be. A password that is set
before and after with a different value is listed as `(set)` becoming `(set, but different)`.
Not during setup on a bridge without an admin password, where the preview needs no sign-in:
there that row would tell whoever sent the file whether a password in it is the stored one.

Nothing is staged on the bridge between the two calls. The apply re-sends the file rather than
confirming a token, so there is no server-side session to expire, to be raced by a second
browser tab, or to apply something other than what was on screen.

`rollback_exists` says whether an undo point is stored **right now**, from an earlier restore —
applying replaces it, so the way back becomes the configuration the bridge has at this moment
rather than the older one. It deliberately does *not* claim that an undo will exist afterwards:
that cannot be known before the copy is attempted, because attempting it is the only thing that
discovers whether it fits. `rollback_stored` in the result answers that, after the fact.

Dropping `?dry_run=true` applies it and reboots when `reboot_required`:

```json
{ "status": "restored", "changed_fields": 2, "reboot_required": true, "rollback_stored": true }
```

### The undo

Immediately before a restore overwrites it, the current configuration is copied to a second NVS
key. `POST /api/v1/actions/undo-restore` **swaps** the two back — pressing it twice returns to
the restored configuration, which is what keeps the button from silently doing
nothing the second time.

`?dry_run=true` answers where the swap would go and does nothing:

```json
{ "same_as_running": false, "change_count": 1, "reboot_required": false,
  "changes": [ { "field": "bridge_name", "before": "Schuur", "after": "Zolder" } ] }
```

`changes` has the shape of the restore preview's, with `before` the running configuration and
`after` the one the swap would make live. `same_as_running: true` means the restore point holds
byte for byte what is stored as the running configuration, so the swap would change nothing. An
empty `changes` with `same_as_running: false` means no setting differs although the stored bytes
do, as when the restore point was written by other firmware.
With no restore point the preview answers `404 no_rollback`, as the swap does. It is not
rate-limited, so the swap can follow it at once.

A restore that is refused, because the configuration is too large to store or the write fails,
leaves the restore point as it was: the undo still goes back to before the last restore that
did happen.

Only a restore creates a restore point; an ordinary `PATCH` does not. Writing one on every save
would double the flash wear and, worse, make "the configuration from before the restore" mean
nothing in particular.

`rollback_stored: false` means no copy was kept: it did not fit, or, on a board that has never
been set up, there was no configuration yet to copy. NVS here is 20 KB shared with the WiFi
stack's own calibration data, so a second copy of the configuration is the first thing that will
not fit — and the restore still goes ahead, because losing the safety net is a smaller harm than
refusing the operation the safety net was for.

When the copy did not fit, a restore point left by an earlier restore is emptied, where the
flash allows it: it would lead back past the restore that just happened, so the undo answers
that there is nothing to go back to.

### Restoring during setup

The setup portal offers the same restore, which is the context that makes the feature worth
having: a factory-reset or replacement board takes a file instead of twenty fields typed by
hand.

It carries the same gate as `/api/v1/provision`, and for the same reason — the portal is **not**
exclusive to first boot. It returns on an already-configured bridge after repeated WiFi failures
(a router reboot reaches that in about two minutes) and its AP is open. So the gate is "does an
admin password exist yet", not "is the portal up": open on a factory-fresh board, authenticated
afterwards.

## Firmware updates

`GET /api/v1/status` carries `bridge.board_id` — a stable slug (`rs485-can`, `relay-1ch`,
`relay-6ch`) matching the PlatformIO environment suffix and the release asset name. The display
name in `board_name` is for people and may be reworded; this one is what a client keys on to ask
for the right image.

`POST /api/v1/ota` takes two optional query parameters:

| Parameter | Effect |
|---|---|
| `board` | Refused with 400 `wrong_board` when it does not match this bridge's `board_id` |
| `sha256` | The image must hash to this, or the upload is refused with `hash_mismatch` **before** the boot partition flips |

Both are optional because a hand-picked `.bin` from the settings page has nothing to compare
against. The dashboard's one-click update supplies both.

`hash_mismatch` is told apart from `write_failed` deliberately: the latter means the flash
refused, the former means the flash did as it was told and the bytes were wrong. The error
message carries both digests, so a corrupted download can be told from the wrong file entirely.

The board check is on metadata, not on the binary — it stops a stale link or a UI bug, not a
client sending whatever it likes. The hash is **integrity, not authenticity**; see
[docs/security.md](security.md).

The check for a newer release runs in the browser, not on the bridge, against the project's
GitHub Pages site. Release assets could not be used: their download redirects to a host that
sends no CORS headers at all, so `fetch()` from a page served off the bridge cannot read them.
Pages sends `access-control-allow-origin: *`, which is also why the web flasher's image is
served from there.

## Auth

HTTP Basic over unencrypted HTTP — the device runs on a trusted LAN, and TLS on an
ESP32 with an async web server isn't worth the complexity here. This is stated explicitly in
`docs/security.md` as a limitation.

Default username `admin`; the password **must** be set during provisioning —
no hardcoded default. Without a password, all mutating endpoints refuse with 401.

**Writes from another site's page are refused (403 `cross_site`).** A browser attaches Basic
credentials it has cached for the bridge by itself, so without this any web page an admin
visits could POST a factory reset or a restore. Every request other than GET/HEAD that carries
an `Origin` header must come from the bridge's own address (Origin host = `Host`; `Origin: null`
is refused), and one that carries `Sec-Fetch-Site` must say `same-origin` or `none`. Browsers
send `Sec-Fetch-Site` only to https and localhost, so on the bridge's own `http://` address the
`Origin` rule decides.

- A client that sends neither header — curl, Home Assistant's `rest_command`, a script — is not
  a browser and is unaffected.
- A dashboard or card running in a browser on another origin is refused by design: call the
  bridge from its server side instead.
- Behind an HTTPS reverse proxy the browser's `Sec-Fetch-Site` decides, whatever `Host` the
  proxy passes on. Behind a plain-HTTP one, pass the original `Host` through (nginx:
  `proxy_set_header Host $http_host`; `$host` drops a non-default port, and the comparison
  includes it).
- A browser setting or extension that forces `Referrer-Policy: no-referrer` makes even the
  bridge's own page send `Origin: null`, and its writes are refused.

A new admin password must be at least 8 bytes, and it cannot be cleared (`null` or `""`) once
set; both are refused with 400 on `security.admin_password`. The same floor applies to a restore
whose backup brings a different password. A stored password from before that rule keeps working
until it is changed. Wrong passwords are throttled (429 `auth_locked`): per source address, and
at most 20 failures a minute across all of them, which an address that has signed in since
boot is exempt from; `docs/security.md` has the numbers and what
"address" means behind a proxy.

## SSE

`GET /api/v1/events` (send `Accept: text/event-stream`) emits a `state` event about once a
second. It carries no readings, only the bridge's poll count (successes + failures since boot):

```
event: state
data: {"polls":1843}
```

A client fetches `/api/v1/status` when `polls` moved; the web interface also refetches when
its last fetch is 5 s old, so uptime, memory and the connection chips keep moving between
polls. Older firmware sends the event with empty data.

Maximum 4 concurrent SSE clients; beyond that the connection is refused. Bounded to protect
the heap. If SSE goes away, the web interface polls `/api/v1/status` every 5 s — SSE is an
optimization, not a dependency.

## Prometheus

> The example below predates the per-device `device="…"` label that every series now
> carries; see [prometheus.md](prometheus.md) for the current shape.

```
# HELP heliograph_inverter_ac_power_watts Current AC output power
# TYPE heliograph_inverter_ac_power_watts gauge
heliograph_inverter_ac_power_watts 1842
heliograph_inverter_online 1
heliograph_inverter_energy_today_kwh 8.42
heliograph_inverter_energy_total_kwh 18452.7
heliograph_poll_success_total 4200
heliograph_poll_failure_total 12
heliograph_rs485_checksum_errors_total 2
heliograph_rs485_timeouts_total 4
heliograph_wifi_rssi_dbm -57
heliograph_uptime_seconds 86400
heliograph_build_info{version="0.1.0",driver="eversolar_legacy"} 1
```

Rules: lowercase, snake_case, base unit in the name, counters end in `_total`. The serial
number is **not** a label (high cardinality); it appears in `build_info` only if truly
needed — the recommendation is to leave it out. Invalid measurements are **omitted**,
not published as 0; Prometheus correctly handles a missing sample.

Can be disabled at compile time with `-DENABLE_PROMETHEUS=0`.
