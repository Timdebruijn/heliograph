# Security model

This device belongs on a trusted local network. The threat model is "other devices on
the same LAN", not "someone holding the PCB in their hands".

## What is enforced

| Topic | Status |
|---|---|
| Global read-only mode | On by default (`security.read_only_mode`); the web UI shows it inverted as *Allow control* under *Access & safety*. While on, every inverter command and every relay move is refused. **This is the outermost gate** — see [What can reach the inverter](#what-can-reach-the-inverter) below, because it is not true that no driver is capable of writing |
| Control paths | Each has its own switch under the global one, off by default: `relays.enabled` (DRM contacts) and `control.inverter_writes_enabled` (inverter setpoints). Opening one does not open the other. Changing a bus address has no switch of its own: the global one, the admin password and an explicit request (REST, or a confirmation per inverter in the web UI) are its gates |
| Unverified setpoints | Served only on a device whose driver option `allow_unverified_writes` is on, and only when the profile reads the setpoint back |
| Modbus TCP server writes | Off; FC6/FC16 from a Modbus TCP *client* → exception 0x01. `modbus.write_enabled` concerns only this server — it has nothing to do with writing to the inverter — and `true` is rejected by config validation |
| Raw TCP bridge | Not implemented |
| REST GET | Unsecured (local network) |
| REST PATCH/POST | HTTP Basic required; **rejected** without a configured password, not left open |
| Cross-site requests (CSRF) | A write a browser sends from another site's page is refused with 403, by `Origin`/`Sec-Fetch-Site`; clients that send neither (curl, scripts) are unaffected. See `docs/rest-api.md` → Auth |
| Admin password | At least 8 bytes when set (PATCH, setup, or a restore that changes it), and it cannot be cleared once set; a stored shorter one from before this rule keeps working. Guessing is throttled, see below |
| Password guessing | Five wrong passwords in a row from one source address lock that address out: 30 s, doubling, max 15 min, and the right password is refused too while it lasts. Across all addresses at most 20 failures a minute; past that every sign-in is refused for 60 s — a limit that 17 aliased addresses cannot get around. The last four addresses that signed in with the right password since boot are exempt from that global limit (not from their own), so an attacker cannot keep the owner out; right after a reboot, until the owner has signed in once, they can. Behind a reverse proxy or NAT the "address" is the proxy, shared by everyone behind it, and a script retrying an old password locks out its own machine. Kept in RAM: a reboot clears it |
| OTA | Same auth + firmware magic check (0xE9) before the first byte hits flash |
| Completing setup | Refuses without an admin password |
| Secrets in logs/REST/MQTT/Prometheus | Never. `serializeConfig()` omits every password **and both usernames** — the MQTT one and `security.admin_username` (not masked, absent); `serializeConfigForStorage()` is the only one that writes them |
| Configuration backup | Passwords omitted unless the operator ticks a box. Admin-gated even redacted. See below |
| Rate limiting | 1 req/s on `/actions/*` |
| Request size | 4096 bytes, rejected with 413 |
| String lengths | Bounded in `validate()`; SSID 32 and PSK 64 are the 802.11/WPA2 limits |
| Hardcoded credentials | None. Verified by scanning the firmware image for strings |

## What can reach the inverter

This section exists because the sentence it replaces was wrong, and wrong in the direction that
matters here: it said no driver in this build can write to an inverter. Two of the six can.

| Driver | Can it write? |
|---|---|
| `eversolar_legacy` | No. `supportsWrite = false`. The vendor protocol document lists write functions, but the driver sends none ([control plan](eversolar-control-plan-2026-11-17.md)) |
| `solax_x1` | No. `supportsWrite = false`. The X1 protocol document lists write functions, an AC power limit among them, but the driver sends none |
| `solarmax` | No. Neither source documents a write, so none is declared |
| `modbus_profile` | **Declares it and implements it** — `execute()` writes one holding register over FC06 and verifies the device's echo. A row is served only when the profile also reads the setpoint back, and only when it is `verified = true` or the device opted in with `allow_unverified_writes`. Every shipped row is `verified = false`, so **no profile writes without that opt-in** |
| `sunspec` | **Declares it and implements it.** `execute()` writes the power-limit registers and the connect/disconnect register. It requires that the inverter published SunSpec model 123, that the block was read, **and** the device's `allow_unverified_writes` opt-in, because SunSpec has no per-row `verified` flag |

**Changing a bus address** (`POST /api/v1/actions/bus-address`) is a write too, and it does not
go through the dispatcher. `security.read_only_mode` refuses it, when the request comes in and
again when it runs. `control.inverter_writes_enabled` does not apply, because it is not a setpoint;
a register nobody confirmed on hardware needs `allow_unverified=true` in the request itself. It is
REST only, behind the admin password: no MQTT topic reaches it.

One thing bypasses all of this, because it is not a command. The AA55/PMU family — EverSolar
and SolaX — is discovered by being *assigned* a bus address, so discovery transmits an address
assignment by design, outside the dispatcher and outside `read_only_mode`. There is no read-only
way to discover such an inverter. SolaX sends a broadcast offline query, which a registered
inverter ignores, the assignment, and addressed reads; its driver never sends a re-register.
EverSolar also broadcasts a re-register ("forget your address") when the first instance starts
and during probing and cold-start registration, so a second EverSolar inverter on the same line
is made to forget its address and re-register. Nothing is configured and the address is
volatile. See
[architecture.md](architecture.md) § discovery.

**So what protects the inverter with the shipped configuration is a chain of gates, all closed
by default:** `security.read_only_mode` (*Allow control* off), then `control.inverter_writes_enabled`,
then the per-device `allow_unverified_writes` opt-in for any setpoint not yet verified on
hardware. Not an absence of capability. If you are relying on this bridge being unable to act on
your inverter — for a rented installation, a warranty condition, or a site where you are not the
only one with LAN access — keep *Allow control* off, and note that every one of these switches is
reachable by anyone who has the admin password.

**Commands over MQTT are only as protected as your broker.** Once control is allowed, anything
that may publish to a bridge's `command/set`, `relay/<n>/set` or `drm/set` topics can steer it;
the bridge does not authenticate MQTT messages itself. Restrict those topics with the broker's
ACLs to the clients that should command it (typically Home Assistant).

The relay/DRM outputs are governed by the same flag plus their own `relays.enabled`, and are
covered in [docs/drm.md](drm.md).

## Known limitations — explicit

**Modbus TCP has no encryption, no authentication and no authorization.** That is the
protocol, not our implementation. Only offer it on a trusted or filtered network.

**HTTP Basic over unencrypted HTTP.** The admin password travels base64-encoded (i.e.
readable) over the network. TLS on an ESP32 with an async web server isn't worth the
complexity here; anyone who wants it should put a reverse proxy in front.

**The cross-site check does not stop DNS rebinding.** A page whose own name has been re-pointed
at the bridge sends an `Origin` equal to its `Host`. It holds no credential for the bridge (a
browser keys those to the bridge's own name), so it reaches only what needs none: the read-only
GETs, and the setup portal's provision and restore routes while no admin password exists, which
anyone on the open setup AP can reach anyway.

**NVS is not encrypted.** The stored configuration contains the WiFi, MQTT and admin
passwords in plain text. Anyone who can read the flash over USB can read them. Flash encryption
would solve this but makes OTA and recovery considerably more complex; given the threat model
(LAN, no physical access) this has not been done. Be aware of it.

**The setup AP is open**, and it is not limited to first boot: the bridge raises it again on
an already-configured device after repeated WiFi failures (a router reboot reaches that in
about two minutes), because without a reset button that portal is the only way back in.

Provisioning over it is therefore gated on whether a credential exists yet, not on whether
the portal happens to be up. On a factory-fresh device `/api/v1/provision` is open — there is
nothing to protect and no password to present. Once an admin password is set, the same
endpoint requires it even while the portal is running. It was previously open in both cases,
which meant anyone in radio range of a bridge whose WiFi had dropped could overwrite its
configuration, including the admin password and the relay gates.

`/api/v1/wifi/scan` carries the same gate, and the setup page asks for the admin password when
the bridge already has one.

**What the open AP still exposes is read access, and that is not nothing.** The web server
listens on every interface, so anyone joining the failure-portal AP reaches the same
unauthenticated read endpoints a LAN user does: `/api/v1/status`, `/devices`, `/diagnostics`,
`/discovery`, `/drivers`, `/config` (GET) and `/metrics`. Between them that is live production
data and the inverter's model and serial number, plus everything `GET /config` carries: your
WiFi SSID and hostname, the MQTT host, port, base topic, discovery prefix and QoS, the Modbus
port and unit ids, the bridge name, the poll interval, the NTP server and timezone, the log
level, the driver id **and its options**, the relay roles, the `*_set` booleans saying which
credentials exist — and `security.read_only_mode`, which tells a stranger whether the relay/DRM
write gate is currently open. The Modbus TCP server on port 502 is reachable from that AP too,
and Modbus has no authentication at all.

None of it is a secret — no password is served anywhere (see the table above) — and none of it
grants control. But "an open AP that appears for a few minutes when your WiFi drops" is a
disclosure surface worth knowing about.

**`security.admin_username` used to be in that list and no longer is.** It is half of a login,
and serving it turned guessing the credentials into guessing only the password. Guessing itself
is throttled as well now; see the table above. It is now omitted from `GET /api/v1/config` exactly as `mqtt.username` always
was.

Be clear-eyed about the size of this. Almost every install keeps the factory `admin`, and for
those an attacker guesses right on the first try either way — the search space only shrinks for
someone who renamed the account. That is also exactly who pays the cost below. The change is
consistency with how the broker credential is already treated, not a meaningful second factor,
and on a device whose Modbus port has no authentication at all it would be silly to claim more.

It is defence in depth rather than a hole closed: HTTP Basic over plain HTTP puts the password
itself on the wire, so a listener who catches someone signing in has had both halves all along.
What goes away is the much lower bar of one unauthenticated GET — no timing, no waiting for an
admin to appear, and on a bridge nobody ever signs into, that GET was the *only* way to get the
username.

> **If you change the admin username, write it down.** There is no way to read it back — that
> is the whole point of the change — and it is not in the logs, the API, MQTT or Prometheus. A
> forgotten username costs a factory reset (BOOT held ~5 s), which erases WiFi, MQTT, the driver
> selection, relay roles and the timezone along with it. Forgetting the *password* always cost
> that; forgetting the username now does too.

The everyday cost is smaller: the sign-in dialog has a username field defaulting to `admin`, and
the settings field behaves like the other credential fields — blank means keep. The dialog
remembers the last username the bridge actually accepted, but only for that tab and that origin,
so `http://heliograph.local` and `http://192.168.1.50` each ask once, and a second tab asks
again.

**The gate has a cost of its own: authenticating over that AP puts the admin password on the
air.** HTTP Basic is base64, not encryption, so a passive listener in radio range of the open
setup AP can read it — and then use it on your LAN. The same is true of the normal web UI over
plain HTTP, but the setup AP is the case where the network itself is open by design. If that
matters to you, do the recovery with the board on a cable-fed network, or factory-reset and
re-provision instead of authenticating over the air.

**Brute-force protection on HTTP Basic is a throttle, not a barrier.** Every endpoint that asks
for the admin password goes through one check, so the limits below apply to all of them (REST
writes, the admin-only GETs, OTA, and provision/restore once a password exists). Five wrong
passwords in a row from one address lock that address out for 30 s, doubling per further
failure up to 15 min, and the right password is refused too while it lasts. Across all addresses,
20 failures within a minute refuse every sign-in for 60 s, except the last four addresses that
signed in correctly since boot. The counters are in RAM, so a reboot clears them. That caps a
guesser at roughly 20 tries a minute, not at zero: a weak password still falls. The 1 req/s on
`/actions/*` is a separate limit and has nothing to do with passwords.

**Nothing in the firmware generates a secret, and there is no random number generator in the
tree at all.** The admin password is set by the operator, every request re-presents it, and
there are no session tokens, cookies or nonces to mint. That is a deliberate absence, not an
oversight — a 2026-07-26 audit confirmed no `esp_random`, `random()`, `rand()` or
`mbedtls_ctr_drbg` call anywhere in `src/`.

It is recorded here because the day that changes, the obvious reach is the wrong one. If a
session token, a CSRF nonce, a pairing code or a generated first-boot password is ever added:

- Use `esp_random()` / `esp_fill_random()`. **Never Arduino's `random()`**, which on ESP32 is a
  seeded PRNG and predictable.
- Do it after the RF subsystem is up. `esp_random()` is only a true hardware RNG while WiFi or
  Bluetooth is active or the bootloader's entropy is still valid; during early boot with the
  radio down — exactly when a first-boot password would be minted — the guarantee is weaker.
- Remember that a generated secret has to reach the user somehow, and every channel this
  bridge has (the open setup AP, plain HTTP, the serial console) is one of the exposures listed
  above.

**A configuration backup with `?secrets=true` is a plaintext credential file.** It holds the
WiFi password, the MQTT password and the admin password exactly as NVS stores them. This is the
one place the firmware will hand a password back to anyone, which is why it is opt-in, off by
default, admin-gated, and labelled in the UI with what actually happens to such a file: it lands
in a downloads folder, syncs to whatever cloud drive is watching that folder, and is the obvious
thing to attach to a bug report. Treat it like a copy of the flash, because that is what it is.

The redacted form — the default — carries no password at all, and the keys are removed rather
than emptied, so nothing round-trips back in as a deliberate "clear this password". It is still
admin-gated: it contains no secret, but it does put every other setting in one convenient
document, and unlike `GET /api/v1/config` nothing needs it except a human who is already signed
in.

Restoring cannot leave the bridge without an admin password. A redacted backup keeps whatever
the bridge already has; on a factory-fresh board there is nothing to keep, and that restore is
refused rather than producing a bridge on your WiFi that nobody can reconfigure.

**The rollback copy holds credentials too.** `config.prev` is a full copy of the previous
configuration, secrets included, in the same unencrypted NVS. A factory reset clears the whole
namespace and takes it along — which is what keeps "erases everything, including passwords"
true.

**The update check is integrity-checked, not authenticated.** The dashboard can offer a newer
release and install it in one click. The release feed publishes a SHA-256 per image; the browser
passes it to the bridge with the upload, and the firmware hashes what it actually wrote and
refuses before the boot partition flips.

Be clear about what that buys. It catches a truncated download, a proxy that mangled the body, a
mangled upload across your LAN, a half-written flash. It does **not** prove the image is one this
project published: the hash travels beside the binary on the same host, so anyone able to replace
one can replace the other. It is a checksum, not a signature.

Two smaller guards ride along. The upload carries the board slug and the firmware refuses an
image built for a different board — all three images start with the same magic byte, so nothing
else in the chain could tell them apart, and the wrong one boots happily on the wrong pins
without the rollback net noticing. And SubtleCrypto is deliberately not used in the page: it
only exists in a secure context, and this dashboard is served over plain HTTP, so a check there
would silently not run. The firmware is the right place for it anyway — it also covers the hop
the page cannot see.

**The bridge itself makes no outbound connection for this.** The check runs in your browser,
against the project's GitHub Pages site. Turning it off in the *Firmware* card on the **Bridge**
tab stops the background request; the "check now" button still works, because that is a
deliberate act.

**OTA images are not cryptographically signed.** The upload is gated by the admin password
and checked for the ESP32 image magic (`0xE9`) before any byte reaches flash, and a bad image
is rolled back by the bootloader — but the magic check only rejects a wrong *file* (a
filesystem image, an HTML error page a proxy substituted), not a malicious *firmware*. Anyone
with the admin password can flash anything that boots. Signed OTA (secure boot v2 + a signed
app) is the mitigation; it is not enabled because it complicates key management, recovery and
the open-source build, and the threat model is a trusted LAN with no physical access. Keep the
admin password strong and the network trusted.

## What an attacker on the LAN can do

| Can | Cannot |
|---|---|
| Read all measurements (REST, Modbus, Prometheus) | Control the inverter while *Allow control* is off, which is the default |
| Command the inverter over MQTT once control is allowed, if the broker lets them publish to the command topics | Command it over REST without the admin password |
| Read the configuration **without secrets** | Read passwords via the API |
| DoS the device with traffic | Disrupt the RS485 polling (separate core, separate task) |
| — | Change settings, OTA, or reboot without the admin password |
