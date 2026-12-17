#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Decodes a raw EverSolar / Zeversolar PMU frame captured from the RS485 bus.

Paste a hex line straight from the firmware's TRACE log (set logging.level = trace):

    RS485 TX AA 55 01 00 00 00 10 00 00 01 10
    RS485 RX AA 55 00 10 01 00 11 82 1C ...

    python3 tools/decode_eversolar.py "AA 55 01 00 00 00 10 00 00 01 10"
    echo "RS485 RX AA 55 00 10 ..." | python3 tools/decode_eversolar.py

The "RS485 TX/RX" prefix, "0x" markers, colons and whitespace are all tolerated, so a line
copied verbatim from the serial monitor works as-is.

It makes a capture readable so the frame format, checksum and payload layout can be checked
against a real inverter, and so the still-unknown fields (IMPEDANCE, NA_*, the tail) can be
logged toward a future mapping. It mirrors the firmware's single-string, dual-string and
three-phase layouts and knows nothing the firmware does not: unknown fields and the payloads of
the diagnostic queries are reported raw, never invented. The authority is
src/protocols/pmu/pmu_protocol.h, src/drivers/eversolar_legacy/eversolar_parser.cpp and
docs/eversolar-protocol.md; keep this file in step with them.
"""

from __future__ import annotations

import argparse
import sys

# --- Frame constants — keep in step with pmu_protocol.h ----------------------------

HEADER = (0xAA, 0x55)
FRAME_OVERHEAD = (
    11  # 2 header + 2 src + 2 dst + 1 control + 1 function + 1 length + 2 checksum
)
OFF_SOURCE = 2
OFF_DESTINATION = 4
OFF_CONTROL = 6
OFF_FUNCTION = 7
OFF_LENGTH = 8
OFF_DATA = 9

PMU_ADDRESS = (0x01, 0x00)
BROADCAST_ADDRESS = (0x00, 0x00)
REGISTER_ACK = 0x06

# Command table from pmu_protocol.h (namespace cmd). Keyed by (control, base function),
# where "base function" is the request code; responses set bit 7 (0x02 -> 0x82).
COMMANDS = {
    (0x10, 0x00): "OFFLINE_QUERY (register: serial number)",
    (0x10, 0x01): "SEND_REGISTER_ADDRESS (register: assign bus address)",
    (0x10, 0x04): "RE_REGISTER (register: broadcast, no response)",
    (0x11, 0x00): "QUERY_DESCRIPTION (read: model/description)",
    (0x11, 0x01): "QUERY_RW_DESCRIPTION (read: writable data numbers)",
    (0x11, 0x02): "QUERY_NORMAL_INFO (read: measurements)",
    (0x11, 0x03): "QUERY_INVERTER_ID (read: id string)",
    (0x11, 0x04): "QUERY_SET_INFO (read: current setting values)",
    (0x11, 0x42): "QUERY_VERSIONS (read: master/slave/logger versions)",
}

# Single-string layout: 14 words / 28 bytes (eversolar_parser.cpp, namespace single).
NORMAL_INFO_SINGLE_BYTES = 28
# Dual-string layout: 16 words / 32 bytes (namespace dual).
NORMAL_INFO_DUAL_BYTES = 32
# Extended variants: the same leading words followed by a tail. A real TL3000-20 sends 44
# (hardware capture: an 8-word tail the parser reads); the dual equivalent is 50 (a 9-word tail
# the parser does not read). Keep in step with
# kNormalInfoSingleStringExtendedBytes / kNormalInfoDualStringExtendedBytes in the parser.
NORMAL_INFO_SINGLE_EXTENDED_BYTES = 44
NORMAL_INFO_DUAL_EXTENDED_BYTES = 50
# Three-phase layout: 24 words / 48 bytes in an order of its own (namespace three,
# kNormalInfoThreePhaseBytes).
NORMAL_INFO_THREE_PHASE_BYTES = 48

# OP_MODE -> status_text, as opModeText in eversolar_parser.cpp. Any other code is reported as
# "Unknown (n)", which is what the firmware publishes for it.
OP_MODE_TEXT = {
    0: "Standby (not feeding)",
    1: "Grid-connected (normal)",
    2: "Fault",
    3: "Permanent fault",
}


# --- Parsing helpers ---------------------------------------------------------------------


def parse_hex(text: str) -> bytes:
    """Turns a pasted log line into bytes, tolerating the RS485 TX/RX prefix and 0x/`:`/space."""
    cleaned = text.strip()
    # Drop a leading "RS485 TX"/"RX" (or bare "TX"/"RX") prefix if present.
    for prefix in ("RS485 TX", "RS485 RX", "TX", "RX"):
        if cleaned.upper().startswith(prefix):
            cleaned = cleaned[len(prefix) :]
            break
    cleaned = (
        cleaned.replace("0x", " ")
        .replace("0X", " ")
        .replace(",", " ")
        .replace(":", " ")
    )
    tokens = cleaned.split()
    try:
        return bytes(int(t, 16) for t in tokens)
    except ValueError as exc:
        sys.exit(f"not valid hex: {exc}")


def word(data: bytes, index: int) -> int:
    """Big-endian uint16 at word index (mirrors readWord)."""
    o = index * 2
    return (data[o] << 8) | data[o + 1]


def signed_word(data: bytes, index: int) -> int:
    """Big-endian int16 at word index (mirrors readSignedWord). Used for TEMP."""
    v = word(data, index)
    return v - 0x10000 if v >= 0x8000 else v


def checksum(data: bytes) -> int:
    """Sum of all bytes, truncated to 16 bits (pmu::checksum in pmu_protocol.h). Not a CRC."""
    return sum(data) & 0xFFFF


def addr_name(a: tuple[int, int]) -> str:
    if a == PMU_ADDRESS:
        return "PMU (this bridge)"
    if a == BROADCAST_ADDRESS:
        return "broadcast"
    if a[0] == 0x00:
        return f"inverter @ 0x{a[1]:02X}"
    return "unknown"


# --- Frame decode ------------------------------------------------------------------------


def decode_frame(data: bytes, layout: str) -> int:
    n = len(data)
    print(f"raw           {n} bytes: {data.hex(' ').upper()}")

    if n < FRAME_OVERHEAD:
        sys.exit(f"too short: need at least {FRAME_OVERHEAD} bytes, got {n}")

    if (data[0], data[1]) != HEADER:
        sys.exit(f"bad header: expected AA 55, got {data[0]:02X} {data[1]:02X}")

    source = (data[OFF_SOURCE], data[OFF_SOURCE + 1])
    destination = (data[OFF_DESTINATION], data[OFF_DESTINATION + 1])
    control = data[OFF_CONTROL]
    function = data[OFF_FUNCTION]
    length = data[OFF_LENGTH]

    expected_total = FRAME_OVERHEAD + length
    payload = data[OFF_DATA : OFF_DATA + length]

    is_response = bool(function & 0x80)
    base_function = function & 0x7F
    name = COMMANDS.get((control, base_function), "UNKNOWN command")

    print("header        AA 55  OK")
    print(f"source        {source[0]:02X} {source[1]:02X}  ({addr_name(source)})")
    print(
        f"destination   {destination[0]:02X} {destination[1]:02X}  ({addr_name(destination)})"
    )
    print(
        f"control/func  {control:02X} {function:02X}  "
        f"{'RESPONSE' if is_response else 'REQUEST'}: {name}"
    )
    print(f"data length   {length} (0x{length:02X})")

    # Length sanity against the actual byte count.
    if n != expected_total:
        print(
            f"length        MISMATCH: length byte implies {expected_total} bytes total, "
            f"buffer is {n} "
            f"({'frame split across reads — capture the whole line' if n < expected_total else 'trailing bytes'})"
        )
    else:
        print(f"length        OK: {expected_total} bytes total")

    # Checksum: sum over everything except the trailing 2 checksum bytes, big-endian.
    rejected = ""
    if n >= expected_total:
        body = data[: OFF_DATA + length]
        calc = checksum(body)
        stated = (data[OFF_DATA + length] << 8) | data[OFF_DATA + length + 1]
        ok = "OK" if calc == stated else "MISMATCH"
        print(f"checksum      stated {stated:#06x}, computed {calc:#06x}  {ok}")
        if calc != stated:
            rejected = "checksum mismatch"
    else:
        rejected = "frame shorter than its length byte"

    # The source and destination are not judged here: which inverter address the firmware
    # expects depends on its registration, which a single frame does not show.
    if rejected:
        print(
            f"verdict       firmware would discard this frame ({rejected}); decoded below for"
        )
        print("              inspection only")

    print(f"payload       {payload.hex(' ').upper() if payload else '(empty)'}")

    # Body-specific decode, only for responses whose format we know.
    if is_response and (control, base_function) == (0x11, 0x02):
        decode_normal_info(payload, layout)
    elif is_response and (control, base_function) == (0x10, 0x00):
        decode_ascii(payload, "serial number")
    elif is_response and (control, base_function) == (0x10, 0x01):
        ack = len(payload) >= 1 and payload[0] == REGISTER_ACK
        print(f"  ACK         {'yes (0x06)' if ack else 'NO — expected 0x06'}")
    elif is_response and (control, base_function) == (0x11, 0x03):
        decode_ascii(payload, "inverter id")

    return 0


def decode_ascii(payload: bytes, label: str) -> None:
    # Mirrors toTrimmedString: NUL terminates, keep printable, trim trailing spaces.
    chars = []
    for b in payload:
        if b == 0x00:
            break
        if 0x20 <= b <= 0x7E:
            chars.append(chr(b))
    text = "".join(chars).rstrip(" ")
    print(f"  {label:11} {text!r}")


def decode_normal_info(payload: bytes, layout: str) -> None:
    n = len(payload)

    if layout == "auto":
        if n in (NORMAL_INFO_SINGLE_BYTES, NORMAL_INFO_SINGLE_EXTENDED_BYTES):
            chosen = "single"
        elif n in (NORMAL_INFO_DUAL_BYTES, NORMAL_INFO_DUAL_EXTENDED_BYTES):
            chosen = "dual"
        elif n == NORMAL_INFO_THREE_PHASE_BYTES:
            chosen = "three"
        else:
            print(
                f"  layout      UnknownLayout: payload is {n} bytes, expected 28/44 "
                f"(single), 32/50 (dual) or 48 (three). Firmware would reject this frame "
                f"(no data published). Force with --layout single|dual|three if this device "
                f"really uses another length."
            )
            return
    else:
        if n < MIN_BYTES[layout]:
            print(
                f"  layout      LayoutMismatch: forced {layout} needs >= {MIN_BYTES[layout]} "
                f"bytes, got {n}"
            )
            return
        chosen = layout

    print(
        f"  layout      {LAYOUT_NAMES[chosen]}{'' if layout == 'auto' else ' [forced]'}"
    )
    _print_measurements(payload, chosen)


MIN_BYTES = {
    "single": NORMAL_INFO_SINGLE_BYTES,
    "dual": NORMAL_INFO_DUAL_BYTES,
    "three": NORMAL_INFO_THREE_PHASE_BYTES,
}
LAYOUT_NAMES = {
    "single": "single-string (14 words)",
    "dual": "dual-string (16 words)",
    "three": "three-phase (24 words)",
}


def _print_measurements(p: bytes, layout: str) -> None:
    def row(field: str, mid: str, value: str) -> None:
        print(f"    {field:<10} {value:<16} {mid}")

    if layout == "single":
        # Word indices from eversolar_parser.cpp namespace single.
        temp = signed_word(p, 0) / 10.0
        e_today = word(p, 1) / 100.0
        vpv = word(p, 2) / 10.0
        ipv = word(p, 3) / 10.0
        iac = word(p, 4) / 10.0
        vac = word(p, 5) / 10.0
        freq = word(p, 6) / 100.0
        pac = word(p, 7)  # no scale factor: raw word is watts
        impedance = word(p, 8)
        e_total = ((word(p, 9) << 16) | word(p, 10)) / 10.0
        na_2 = word(p, 11)
        hours = word(p, 12)
        op_mode = word(p, 13)
        e_total_hi = word(p, 9)

        row("TEMP", "inverter.temperature", f"{temp:.1f} °C")
        row("E_TODAY", "energy.today", f"{e_today:.2f} kWh")
        row("VPV", "dc.mppt_1.voltage", f"{vpv:.1f} V")
        row("IPV", "dc.mppt_1.current", f"{ipv:.1f} A")
        row("IAC", "ac.phase_l1.current", f"{iac:.1f} A")
        row("VAC", "ac.phase_l1.voltage", f"{vac:.1f} V")
        row("FREQUENCY", "ac.frequency", f"{freq:.2f} Hz")
        row("PAC", "ac.power.total", f"{pac} W")
        row("E_TOTAL", "energy.total", f"{e_total:.1f} kWh")
        row("HOURS_UP", "inverter.operating_hours", f"{hours} h")
        _print_status(op_mode)
        _print_unknowns(impedance=impedance, na={"NA_2 (word 11)": na_2})
        if len(p) == NORMAL_INFO_SINGLE_EXTENDED_BYTES:
            _print_tail(p)
        _print_e_total_note(e_total_hi)
    elif layout == "dual":
        # Word indices from eversolar_parser.cpp namespace dual. IAC, VAC and PAC sit at other
        # words than in single.
        temp = signed_word(p, 0) / 10.0
        e_today = word(p, 1) / 100.0
        vpv = word(p, 2) / 10.0
        vpv2 = word(p, 3) / 10.0
        ipv = word(p, 4) / 10.0
        ipv2 = word(p, 5) / 10.0
        iac = word(p, 6) / 10.0
        vac = word(p, 7) / 10.0
        freq = word(p, 8) / 100.0
        pac = word(p, 9)
        na_0 = word(p, 10)
        e_total = ((word(p, 11) << 16) | word(p, 12)) / 10.0
        na_2 = word(p, 13)
        hours = word(p, 14)
        op_mode = word(p, 15)
        e_total_hi = word(p, 11)

        row("TEMP", "inverter.temperature", f"{temp:.1f} °C")
        row("E_TODAY", "energy.today", f"{e_today:.2f} kWh")
        row("VPV", "dc.mppt_1.voltage", f"{vpv:.1f} V")
        row("VPV2", "dc.mppt_2.voltage", f"{vpv2:.1f} V")
        row("IPV", "dc.mppt_1.current", f"{ipv:.1f} A")
        row("IPV2", "dc.mppt_2.current", f"{ipv2:.1f} A")
        row("IAC", "ac.phase_l1.current", f"{iac:.1f} A")
        row("VAC", "ac.phase_l1.voltage", f"{vac:.1f} V")
        row("FREQUENCY", "ac.frequency", f"{freq:.2f} Hz")
        row("PAC", "ac.power.total", f"{pac} W")
        row("E_TOTAL", "energy.total", f"{e_total:.1f} kWh")
        row("HOURS_UP", "inverter.operating_hours", f"{hours} h")
        _print_status(op_mode)
        _print_unknowns(
            impedance=None, na={"NA_0 (word 10)": na_0, "NA_2 (word 13)": na_2}
        )
        _print_e_total_note(e_total_hi)
    else:
        # Word indices from eversolar_parser.cpp namespace three. Both 32-bit values are high
        # word first; the scale of HOURS_UP is not yet checked against a display.
        temp = signed_word(p, 0) / 10.0
        vpv = word(p, 1) / 10.0
        vpv2 = word(p, 2) / 10.0
        ipv = word(p, 3) / 10.0
        ipv2 = word(p, 4) / 10.0
        e_total = ((word(p, 5) << 16) | word(p, 6)) / 10.0
        hours = (word(p, 7) << 16) | word(p, 8)
        pac = word(p, 9)
        op_mode = word(p, 10)
        e_today = word(p, 11) / 100.0
        iac = word(p, 12) / 10.0
        vac = word(p, 13) / 10.0
        freq = word(p, 14) / 100.0
        iac2 = word(p, 15) / 10.0
        vac2 = word(p, 16) / 10.0
        iac3 = word(p, 17) / 10.0
        vac3 = word(p, 18) / 10.0

        row("TEMP", "inverter.temperature", f"{temp:.1f} °C")
        row("E_TODAY", "energy.today", f"{e_today:.2f} kWh")
        row("VPV", "dc.mppt_1.voltage", f"{vpv:.1f} V")
        row("VPV2", "dc.mppt_2.voltage", f"{vpv2:.1f} V")
        row("IPV", "dc.mppt_1.current", f"{ipv:.1f} A")
        row("IPV2", "dc.mppt_2.current", f"{ipv2:.1f} A")
        row("IAC", "ac.phase_l1.current", f"{iac:.1f} A")
        row("VAC", "ac.phase_l1.voltage", f"{vac:.1f} V")
        row("IAC2", "ac.phase_l2.current", f"{iac2:.1f} A")
        row("VAC2", "ac.phase_l2.voltage", f"{vac2:.1f} V")
        row("IAC3", "ac.phase_l3.current", f"{iac3:.1f} A")
        row("VAC3", "ac.phase_l3.voltage", f"{vac3:.1f} V")
        row("FREQUENCY", "ac.frequency", f"{freq:.2f} Hz")
        row("PAC", "ac.power.total", f"{pac} W")
        row("E_TOTAL", "energy.total", f"{e_total:.1f} kWh")
        row("HOURS_UP", "inverter.operating_hours", f"{hours} h")
        # No E_TOTAL note: the reference implementation has no three-phase layout to compare with.
        _print_status(op_mode)
        _print_unknowns(
            impedance=None,
            na={
                f"word {i}": word(p, i)
                for i in range(19, NORMAL_INFO_THREE_PHASE_BYTES // 2)
            },
        )


def _print_status(op_mode: int) -> None:
    text = OP_MODE_TEXT.get(op_mode, f"Unknown ({op_mode})")
    print(
        f'    OP_MODE    {op_mode} (0x{op_mode:04X})  status_code, status_text "{text}"'
    )
    # As the driver derives it: 2 and 3 are a fault, 0 and 1 are not, any other mode is unknown
    # and publishes null rather than "no fault".
    fault = {0: "0", 1: "0", 2: "1", 3: "1"}.get(op_mode, "null")
    print(f"    FAULT      {fault:<16} inverter.fault")


def _print_tail(p: bytes) -> None:
    # The 8-word tail of the 44-byte single-string payload (NormalInfoTail in
    # eversolar_parser.h): six fault values, then the two error words.
    faults = " ".join(f"{word(p, i):04X}" for i in range(14, 20))
    print(f"  tail        fault values (words 14-19) {faults}")
    print(
        f"              error words (words 20-21) {word(p, 20):04X} {word(p, 21):04X}"
    )


def _print_unknowns(impedance: int | None, na: dict[str, int]) -> None:
    print(
        "  unknown fields (logged raw, not published — see docs/eversolar-protocol.md):"
    )
    if impedance is not None:
        print(
            f"    IMPEDANCE  raw = {impedance} (0x{impedance:04X})  unit/scale unknown"
        )
    for label, value in na.items():
        print(f"    {label:<10} raw = {value} (0x{value:04X})")


def _print_e_total_note(e_total_hi: int) -> None:
    if e_total_hi:
        delta = e_total_hi * 0.1
        print(
            f"  note        E_TOTAL_HI = {e_total_hi}; our uint32 value is +{delta:.1f} kWh "
            f"vs eversolar-monitor (its /65535 bug). Expected, not an error."
        )


def main() -> int:
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter
    )
    parser.add_argument(
        "frame", nargs="?", help="hex bytes of one frame (default: read from stdin)"
    )
    parser.add_argument(
        "--layout",
        choices=("auto", "single", "dual", "three"),
        default="auto",
        help="payload layout for QUERY_NORMAL_INFO; auto derives it from length "
        "(default), single/dual/three force it",
    )
    args = parser.parse_args()

    text = args.frame if args.frame is not None else sys.stdin.read()
    if not text.strip():
        parser.error("no frame given (pass hex as an argument or on stdin)")

    return decode_frame(parse_hex(text), args.layout)


if __name__ == "__main__":
    raise SystemExit(main())
