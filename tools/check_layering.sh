#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Enforces the invariants that are cheap to check mechanically: the layering rules from
# docs/architecture.md, plus one rule per class of mistake that reached the tree unnoticed.
# Run in CI and before every PR.
set -uo pipefail

cd "$(dirname "$0")/.."
status=0

echo "==> 1. Brand-specific knowledge must live only in src/drivers/"
# Applies to comments too: otherwise the rule rots into "well, it is only a comment".
#
# One exemption, marked in the source with LEGACY-CONFIG-ID: a driver id that was RENAMED still
# has to be recognised when it comes back off flash, so the config migration must name it once.
# That is a dead identifier, not brand knowledge, and splicing the string together to dodge the
# grep would hide exactly what the grep is for. The per-line marker keeps the exemption
# greppable, so it cannot widen into "config may talk about brands".
marked=$(grep -rn 'LEGACY-CONFIG-ID' src/ --exclude-dir=drivers 2>/dev/null | wc -l | tr -d ' ')
if [ "$marked" -gt 1 ]; then
    # The exemption covers exactly one dead identifier. A second marker is either a second
    # rename (write the reason down and raise this number deliberately) or a marker used to
    # silence an unrelated brand-name leak. Either way it is a decision, not something to
    # inherit silently.
    echo "FAIL: $marked LEGACY-CONFIG-ID markers outside src/drivers/; exactly 1 is expected:"
    grep -rn 'LEGACY-CONFIG-ID' src/ --exclude-dir=drivers
    status=1
fi
# Keep this list in step with profiles/, and ahead of it: a brand named in a comment before it
# has a profile (a meter, a battery, a network device) must already fail this grep. Everything
# after the inverter vendors is a brand the project has researched, planned for, or owns
# hardware from, with no profile yet. An unused name costs nothing; a missing one lets the rule
# quietly stop applying.
if hits=$(grep -rniE 'eversolar|zeversolar|growatt|solax|deye|sunsynk|solis|goodwe|sungrow|huawei|homewizard|shelly|eastron|chint|solarmax|sputnik|omnik|trannergy|aeg|solarcube' \
        src/ --exclude-dir=drivers 2>/dev/null | grep -v 'LEGACY-CONFIG-ID'); then
    echo "FAIL: manufacturer names found outside src/drivers/:"
    echo "$hits"
    status=1
else
    echo "OK"
fi

echo "==> 2. The host-testable core must not depend on Arduino or ESP-IDF"
# These translation units are compiled by env:native. An Arduino include here means protocol
# logic has drifted into something the host tests cannot cover.
core_paths=(
    src/device
    src/protocols/byte_order.h
    src/diagnostics/frame_capture.h
    src/diagnostics/frame_capture.cpp
    src/protocols/modbus/modbus_rtu.h
    src/protocols/modbus/modbus_rtu.cpp
    src/protocols/pmu/pmu_protocol.h
    src/protocols/pmu/pmu_protocol.cpp
    src/protocols/pmu/pmu_transaction.h
    src/protocols/pmu/pmu_transaction.cpp
    src/protocols/maxtalk/maxtalk.h
    src/protocols/maxtalk/maxtalk.cpp
    src/network/rtc_time.h
    src/network/rtc_time.cpp
    src/drivers/eversolar_legacy/eversolar_parser.h
    src/drivers/eversolar_legacy/eversolar_parser.cpp
    src/drivers/solax_x1/solax_parser.h
    src/drivers/solax_x1/solax_parser.cpp
)
if hits=$(grep -rnE '#include[[:space:]]*[<"](Arduino|WiFi|HardwareSerial|esp_|driver/|freertos)' \
        "${core_paths[@]}" 2>/dev/null); then
    echo "FAIL: platform headers in the host-testable core:"
    echo "$hits"
    status=1
else
    echo "OK"
fi

echo "==> 3. Fixtures are in sync with their generator"
before=$(cat test/fixtures/eversolar_frames.h 2>/dev/null)
python3 tools/gen_fixtures.py >/dev/null
if [ "$before" != "$(cat test/fixtures/eversolar_frames.h)" ]; then
    echo "FAIL: test/fixtures/eversolar_frames.h is stale; commit the regenerated file"
    status=1
else
    echo "OK"
fi

echo "==> 3b. The coverage matrix is in sync with the profiles"
# Same rule as the fixtures above, for the same reason: a coverage table maintained by hand goes
# wrong in the direction that matters, claiming a channel a profile stopped mapping.
if python3 tools/gen_coverage.py --check; then
    :
else
    status=1
fi

echo "==> 3c. The generator refuses a verified write row without a read-back"
# No shipped profile sets verified = true, so nothing else ever executes that refusal.
if python3 tools/check_readback_rule.py; then
    :
else
    status=1
fi

echo "==> 3d. The generator refuses a byte selector wherever it cannot be honoured"
# A profile using the key only ever exercises the accepted case.
if python3 tools/check_byte_rule.py; then
    :
else
    status=1
fi

echo "==> 3e. The generator refuses a key a profile section does not have"
# Every shipped profile is spelt correctly, so nothing else ever executes that refusal either.
if python3 tools/check_unknown_keys.py; then
    :
else
    status=1
fi

echo "==> 4. Every REST payload builder is reachable from a route"
# A builder with no route is dead code that unit tests happily cover.
unrouted=""
for fn in $(grep -oE "^bool build[A-Za-z]+" src/outputs/rest/rest_payloads.cpp | sed 's/^bool //'); do
    if ! grep -q "$fn" src/outputs/rest/rest_api.cpp; then
        unrouted="$unrouted $fn"
    fi
done
if [ -n "$unrouted" ]; then
    echo "FAIL: payload builders with no route:$unrouted"
    status=1
else
    echo "OK"
fi

echo "==> 5. setup() applies TZ before it writes its first stamped log line"
# formatLogTimestamp renders through localtime_r, so a log:: call made while TZ is still unset
# comes out in UTC with nothing marking it as such. A cold start hides this (no valid clock yet,
# so it falls back to an uptime stamp); a warm reset such as an OTA reboot keeps the clock and
# shows it.
#
# Line order in setup() is the whole invariant, hence a positional check rather than a unit
# test: main.cpp is not host-compilable.
setup_start=$(grep -n '^void setup()' src/main.cpp | head -1 | cut -d: -f1)
setup_end=$(grep -n '^void loop()' src/main.cpp | head -1 | cut -d: -f1)
if [ -z "$setup_start" ] || [ -z "$setup_end" ]; then
    echo "FAIL: could not locate setup()/loop() in src/main.cpp; this check needs updating"
    status=1
else
    # Comment lines are stripped first: prose about log:: calls is not a log:: call.
    tz_line=$(awk -v a="$setup_start" -v b="$setup_end" \
        'NR>a && NR<b && $0 !~ /^[[:space:]]*\/\// && /tzset\(\)/ {print NR; exit}' src/main.cpp)
    log_line=$(awk -v a="$setup_start" -v b="$setup_end" \
        'NR>a && NR<b && $0 !~ /^[[:space:]]*\/\// && /log::(trace|debug|info|warn|error)\(/ {print NR; exit}' \
        src/main.cpp)
    if [ -z "$tz_line" ]; then
        echo "FAIL: no tzset() in setup(); every stamped boot line would render in UTC"
        status=1
    elif [ -n "$log_line" ] && [ "$log_line" -lt "$tz_line" ]; then
        echo "FAIL: src/main.cpp:$log_line logs before the tzset() on line $tz_line;"
        echo "      that line renders in UTC after a warm reset, unmarked"
        status=1
    else
        echo "OK"
    fi
fi

echo "==> 6. Every test that is written is also registered"
# A `static void test_x()` with no matching RUN_TEST compiles, reads as coverage, and never
# runs. Clang says "unused function" only on a fresh compile of that one file, so a normal
# incremental run never shows it.
unregistered=""
for f in test/*/test_main.cpp; do
    for fn in $(grep -oE '^static void (test_[A-Za-z0-9_]+)\(\)' "$f" | awk '{print $3}' |
                sed 's/()$//'); do
        if ! grep -q "RUN_TEST($fn)" "$f"; then
            unregistered="$unregistered $f:$fn"
        fi
    done
done
if [ -n "$unregistered" ]; then
    echo "FAIL: tests defined but never run:"
    for hit in $unregistered; do
        echo "      $hit"
    done
    status=1
else
    echo "OK"
fi

echo "==> 7. A test using std::str*/std::mem* includes <cstring>"
# Clang on macOS pulls <cstring> in through another header, GCC on the CI runner does not: a
# test using std::strstr compiles locally and fails in CI.
missing=""
for f in test/*/test_main.cpp test/support/*.h; do
    [ -f "$f" ] || continue
    if grep -qE 'std::(strstr|strlen|strcmp|strncmp|memcpy|memcmp|memset)\(' "$f" &&
       ! grep -q '#include <cstring>' "$f"; then
        missing="$missing $f"
    fi
done
if [ -n "$missing" ]; then
    echo "FAIL: uses std::str*/std::mem* without including <cstring>:"
    for hit in $missing; do echo "      $hit"; done
    status=1
else
    echo "OK"
fi

echo "==> 8. No comment cites a line number in our own source"
# A "see main.cpp:492" is correct on the day it is written and wrong after the next edit to that
# file. Name the function or the concept instead; those move with the code.
#
# Only OUR files. A pointer into a pinned library (WebRequest.cpp:114 in rest_api.h) is
# verifiable against a fixed version and does not drift, so it is allowed.
#
# Portability: no `find -printf` (GNU only). On the macOS BSD find it yields nothing, which
# turned the filename alternation into an empty group matching every `{width:02X}` in tools/.
lineref=""
for f in $(git ls-files 'src/*.cpp' 'src/*.h' 'test/*.cpp' 'test/*.h' 'tools/*.py' \
           ':!:src/web/assets/*'); do
    for cited in $(grep -oE '[A-Za-z_][A-Za-z0-9_]*\.(cpp|h|py|sh):[0-9]+' "$f" | sort -u); do
        base=${cited%%:*}
        # Ours only: a pointer into a pinned library is verifiable against a fixed version.
        if git ls-files --error-unmatch "*/$base" >/dev/null 2>&1; then
            lineref="$lineref
      $f cites $cited"
        fi
    done
done
if [ -n "$lineref" ]; then
    echo "FAIL: comment points at a line number in our own source, which will drift:"
    printf '%s\n' "$lineref" | sed '/^[[:space:]]*$/d'
    status=1
else
    echo "OK"
fi

echo "==> 9. Every documentation link points at something the public can actually open"
# A link check that only asks "does this file exist" passes on the author's machine and fails
# for everyone else: an ignored file is present locally and absent from the clone. Ask git, not
# the filesystem.
#
# Directories are checked by whether they CONTAIN a tracked file -- git tracks files, not
# directories, so `git ls-files <dir>` returning anything means the link resolves on GitHub.
if link_report=$(python3 - <<'PYEOF'
import pathlib, re, subprocess, sys

tracked = set(subprocess.run(["git", "ls-files"], capture_output=True, text=True).stdout.split())
tracked_dirs = {str(pathlib.PurePosixPath(t).parent) for t in tracked}
root = pathlib.Path(".").resolve()
bad = []


def slug(heading: str) -> str:
    """GitHub's heading anchor: lowercase, punctuation dropped, EACH space to a hyphen.

    "## 6.5 Recording a driver" -> "65-recording-a-driver": the dot vanishes rather than
    becoming a hyphen, which is exactly the kind of detail nobody gets right by hand.

    One space per hyphen, not one per RUN of spaces. "Recovery - hold BOOT" with an em dash
    leaves two spaces once the dash is dropped, and therefore two hyphens. Collapsing them was
    the first version of this function, and it reported a correct link in README.md as broken --
    a check that cries wolf gets switched off, so the slug rule has to be exact.
    """
    s = heading.strip().lstrip("#").strip().lower()
    s = re.sub(r"[^\w\s-]", "", s)
    return re.sub(r"\s", "-", s)


def anchors_in(path: pathlib.Path) -> set:
    """Heading slugs, skipping fenced code blocks.

    A hash inside a fenced block is a shell comment, not a heading. This project's own docs are
    full of them -- the capture examples start with "# Heliograph driver capture ..." -- and
    counting those as anchors makes the check fail OPEN: a link to a heading that no longer
    exists could match one of these phantoms and be waved through. A checker with false
    negatives is worse than none, because it is trusted. There were 13 such phantoms across two
    documents when this was added.

    The fence marker is built rather than written out. A literal backtick run inside this
    heredoc breaks the SHELL parser -- the heredoc sits in a $(...) substitution, where bash
    still tracks backticks as legacy command substitution even though the delimiter is quoted.
    It cost a run of this script to find out.
    """
    fence = chr(96) * 3
    found = set()
    fenced = False
    for line in path.read_text(encoding="utf-8").splitlines():
        if line.lstrip().startswith(fence):
            fenced = not fenced
            continue
        if not fenced and line.startswith("#"):
            found.add(slug(line))
    return found


for doc in sorted(pathlib.Path(".").rglob("*.md")):
    if ".git" in doc.parts or ".pio" in doc.parts:
        continue
    if str(doc) not in tracked:
        continue  # only published documents can mislead a reader
    text = doc.read_text(encoding="utf-8")
    for m in re.finditer(r"\[([^\]]*)\]\(([^)#]+)(#[^)]*)?\)", text):
        target = m.group(2)
        if target.startswith(("http://", "https://", "mailto:")):
            continue
        try:
            rel = str((doc.parent / target).resolve().relative_to(root))
        except ValueError:
            continue  # outside the repo; not ours to judge
        line_no = text[: m.start()].count(chr(10)) + 1
        if rel not in tracked and rel not in tracked_dirs:
            bad.append(f"{doc}:{line_no} -> {target}")
            continue
        # The ANCHOR, not just the file. A link to a real document at a heading that no longer
        # exists lands the reader at the top of it with no sign anything is wrong -- which is
        # worse than a 404, because it looks like it worked. This rule was written checking only
        # the path, and a renamed heading in the very same commit slipped straight through it
        # (found by review, 2026-08-02).
        anchor = (m.group(3) or "")[1:]
        if anchor and rel.endswith(".md") and rel in tracked:
            if anchor not in anchors_in(root / rel):
                bad.append(f"{doc}:{line_no} -> {target} (no such heading)")

if bad:
    print("\n".join(bad))
    sys.exit(1)
PYEOF
    ); then
    echo "OK"
else
    echo "FAIL: documentation links to files that are not in the repository:"
    echo "$link_report"
    status=1
fi

echo "==> 10. The ESP32 platform version is written the way the release tag is written"
# pioarduino zero-pads the middle component: 55.03.39, 55.03.311. That is the release tag, and
# also the `version` in the platform's own platform.json, so it is what the download URL needs
# and what `pio pkg list` prints. Drop the zero and the string matches no tag and no package.
#
# Matches the SHAPE (55.<one digit>.<digit>), not a list of known-bad versions, so the next
# release is covered without editing this rule.
#
# The leading guard is needed: without it the pattern matches the tail of every IPv4 netmask
# (255.0.0.0 contains "55.0."). A digit or a dot in front means part of a longer number.
if padding=$(git grep -nE '(^|[^0-9.])55\.[0-9]\.[0-9]' -- ':!:.pio' 2>/dev/null) && [ -n "$padding" ]; then
    echo "FAIL: platform version is missing the zero padding pioarduino's tags use:"
    echo "$padding"
    status=1
else
    echo "OK"
fi

echo "==> 11. A bare-string REST route never swallows another route"
# A bare-string URI gets Type::BackwardCompatible in ESPAsyncWebServer -- `_value == path ||
# path.startsWith(_value + "/")`. NOT the type its own AsyncURIMatcher::prefix() gives you, which
# is looser still (a bare startsWith, so it would match /api/v1/captureXYZ too). So a bare
# "/api/v1/capture" answers /api/v1/capture/driver and every other path beneath it, and whichever
# route was registered FIRST wins. The routing lives inside `#if defined(ESP32)`, which the host
# tests do not compile, so nothing else catches it. The fix is AsyncURIMatcher::exact: a route
# that should answer one URL says so (see the note above /api/v1/devices in rest_api.cpp).
#
# THREE REGISTRATION FORMS, and only one of them is dangerous:
#
#   g_server->on("/x", ...)                       bare string -> matches /x AND /x/anything
#   g_server->on(AsyncURIMatcher::exact("/x"))    exact       -> matches /x only, swallows nothing
#   g_server->on(AsyncURIMatcher::prefix("/x/"))  prefix      -> deliberate, e.g. /api/v1/devices/<id>
#
# So the rule is not "no route is a prefix of another" -- that would condemn the devices routes,
# which are correct by design. It is: a BARE STRING route must not be a prefix of any other
# registered path. Exact routes are listed too, because they are what can be swallowed.
#
# AsyncEventSource paths are collected as well: it is a handler with a URI like any other.
# stderr is folded in so that a traceback (a moved file, a syntax slip in the block below) ends
# up in $route_report; otherwise the FAIL prints a heading and no reason.
if route_report=$(python3 - 2>&1 <<'PYEOF'
import re, sys

src = open("src/outputs/rest/rest_api.cpp", encoding="utf-8").read()

# Parsed from the whole file rather than line by line. The first version of this rule grepped
# `g_server->on("..."` on one line and silently missed /api/v1/provision and /api/v1/ota, whose
# URI sits on the continuation line -- a check that reports OK while not looking is the failure
# mode this rule exists to prevent.
#
# The METHOD is captured too, and that is not decoration. canHandle() tests
# `_method.matches(request->method())` BEFORE the URI, so GET /x and POST /x/y never collide.
# Ignoring that would fail the build on a pair this project is very likely to write -- it already
# pairs GET resources with POST siblings all over /api/v1/actions/.
BARE = re.compile(r'->on\(\s*"([^"]+)"\s*,\s*(HTTP_\w+)')
MATCHED = re.compile(r'AsyncURIMatcher::(?:exact|prefix)\(\s*"([^"]+)"\s*\)\s*,\s*(HTTP_\w+)')
EVENTS = re.compile(r'AsyncEventSource\(\s*"([^"]+)"')

bare = set(BARE.findall(src))
every = bare | set(MATCHED.findall(src)) | {(p, "HTTP_GET") for p in EVENTS.findall(src)}

# A rule that stops finding routes must say so rather than pass. Renaming g_server, or moving
# every route to a helper, would otherwise turn this into a green check over an empty set.
if len(every) < 20:
    print(f"      only {len(every)} routes found; this rule has stopped seeing them")
    sys.exit(1)

def overlaps(m1, m2):
    return m1 == m2 or "HTTP_ANY" in (m1, m2)

bad = []
for a, ma in sorted(bare):
    # "/" swallows nothing: reaching a subpath would take startsWith("//").
    if a == "/":
        continue
    for b, mb in sorted(every):
        if b != a and b.startswith(a + "/") and overlaps(ma, mb):
            bad.append(f"      {a} [{ma}]  swallows  {b} [{mb}]")

if bad:
    print("\n".join(bad))
    sys.exit(1)
PYEOF
    ); then
    echo "OK"
else
    echo "FAIL: a bare-string route matches paths that belong to another route."
    echo "      Registration order decides which one answers. Use AsyncURIMatcher::exact():"
    echo "$route_report"
    status=1
fi
# KNOWN LIMIT: the relay routes are built at runtime (`/api/v1/relays/<n>/set`, from a
# std::string), so no static reading finds them. A bare string "/api/v1/relays" added later
# would swallow them all and this rule would say OK.

echo "==> 12. No PMU command with a control code of 0x12 or higher exists under src/"
# Control 0x12 is WRITE and 0x13 is EXECUTE. The wire allow-list test only covers paths a test
# can reach; this covers the rest, by refusing to let such a CommandCode be written at all.
# Nothing is allowed today. A later change that adds a gated bench write has to touch this rule
# in the same PR, which is the point: it cannot happen by accident.
#
# Matches a temporary (CommandCode{0x12, ...}, CommandCode {0X1f, ...}), a named constant
# (CommandCode kName{0x13, ...}, how pmu::cmd declares them) and copy-list-initialisation
# (CommandCode k = {0x20, ...}), braces or parentheses, upper- or lowercase hex, any control
# from 0x12 to 0xFF. Known gaps, accepted because no construction site in this tree looks like
# them: a decimal literal, a variable, a bare `return {0x12, ...}`, or assigning `.control`.
if hits=$(grep -rnE 'CommandCode([[:space:]]+[A-Za-z_][A-Za-z0-9_]*)?[[:space:]]*=?[[:space:]]*[{(][[:space:]]*0[xX]0*(1[2-9a-fA-F]|[2-9a-fA-F][0-9a-fA-F])' src/ 2>/dev/null); then
    echo "FAIL: a PMU command with control >= 0x12 (WRITE/EXECUTE) is constructed:"
    echo "$hits"
    status=1
else
    echo "OK"
fi

echo
if [ $status -eq 0 ]; then
    echo "RESULT: PASS"
else
    # One unambiguous verdict on the last line: ending on the last check's "OK" would make
    # `check_layering.sh | tail -1` report success while an earlier check failed.
    echo "RESULT: FAIL"
fi
exit $status
