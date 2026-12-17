#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
#
# Refuses a tag that disagrees with the version the firmware reports about itself.
#
# There are two versions in a release. The workflow takes its number from the TAG NAME; the
# firmware reports the #defines in src/main.cpp, and that is what lands in /api/v1/status, the
# Modbus identity block and the Home Assistant device. Tag without bumping and every bridge
# reports the old number while latest.json advertises the new one -- and the dashboard's update
# check compares exactly those two, so it offers the same update forever, to everyone.
#
# Usage:
#   tools/check_version.sh            # print what the firmware declares
#   tools/check_version.sh v0.19.0    # check a tag before creating it
#   GITHUB_REF_NAME=v0.19.0 tools/check_version.sh
set -euo pipefail

source_file="src/main.cpp"

read_define() {
    # The define, not the rendered string: the string is assembled by the preprocessor and
    # cannot be read out of the source without one.
    local name="$1"
    local value
    value=$(grep -oE "^#define ${name} [0-9]+" "$source_file" | grep -oE '[0-9]+$' || true)
    if [ -z "$value" ]; then
        echo "check_version: cannot read ${name} from ${source_file}" >&2
        exit 2
    fi
    printf '%s' "$value"
}

declared="$(read_define HELIOGRAPH_VERSION_MAJOR).$(read_define HELIOGRAPH_VERSION_MINOR).$(read_define HELIOGRAPH_VERSION_PATCH)"

# An explicit argument is always checked. GITHUB_REF_NAME is only checked for a tag ref (or,
# without GITHUB_REF_TYPE, a v-shaped name): in ordinary CI it holds a branch name, and reading
# "main" as a version would fail every pull request for a reason unrelated to the change.
tag="${1:-}"

if [ "$tag" = "--self-test" ]; then
    self_fail=0
    # Driven through the ENVIRONMENT and with no argument, because that is how release.yml
    # invokes this (`run: bash tools/check_version.sh`). Passing a tag as an argument would
    # skip the ref-type guard, which is where a wrongly unchecked ref gets through.
    expect() {  # expect <wanted-exit> <ref-type> <ref-name>
        local want="$1" rt="$2" rn="$3" got=0
        GITHUB_REF_TYPE="$rt" GITHUB_REF_NAME="$rn" "$0" >/dev/null 2>&1 || got=$?
        if [ "$got" -ne "$want" ]; then
            echo "check_version self-test: ${rt} '${rn}' exited ${got}, expected ${want}" >&2
            self_fail=1
        fi
    }
    expect 0 tag "v${declared}"
    expect 0 tag "v${declared}-rc1"
    # release.yml triggers on "v*", so each of these tags builds and publishes: none may pass
    # unchecked.
    expect 1 tag "vtest"
    expect 1 tag "v-wip"
    expect 1 tag "v"
    expect 1 tag "v1.2"
    expect 1 tag "v0.0.0"
    # A branch must never be read as a version, whatever it is called.
    expect 0 branch "v-something"
    expect 0 branch "main"
    # And with no ref type at all -- not Actions, or a runner that stopped setting it -- a
    # v-shaped name is still checked rather than waved through.
    expect 1 "" "vtest"
    expect 0 "" ""
    if [ "$self_fail" -eq 0 ]; then
        echo "check_version self-test: OK"
    fi
    exit "$self_fail"
fi

# A release is identified by the REF TYPE, not by the shape of the name. GITHUB_REF_NAME holds
# a branch name in ordinary CI, and release.yml triggers on "v*": a name-shape test would let a
# tag such as vtest, v-wip or a bare v publish with no version check, and release.yml names the
# release ${GITHUB_REF_NAME#v}, so vtest would ship as "test".
if [ -z "$tag" ]; then
    case "${GITHUB_REF_TYPE:-}" in
        tag) tag="${GITHUB_REF_NAME:-}" ;;
        # Unset means this is not a GitHub Actions run -- or a runner that stopped providing
        # the variable. Fall back to the name-shape heuristic rather than to NO CHECK: a
        # branch wrongly read as a version is a loud failure on a pull request, and a release
        # that skips its version check is a silent one. Given the choice, be loud.
        "")  case "${GITHUB_REF_NAME:-}" in v*) tag="$GITHUB_REF_NAME" ;; esac ;;
    esac
fi
if [ -z "$tag" ]; then
    echo "$declared"
    exit 0
fi

# The tag must BE a version, not merely begin with a v.
if ! printf '%s' "$tag" | grep -qE '^v[0-9]+\.[0-9]+\.[0-9]+(-[A-Za-z0-9.]+)?$'; then
    cat >&2 <<EOF
check_version: FAIL

  tag ${tag} is not a version tag.

Expected vMAJOR.MINOR.PATCH, optionally with a pre-release suffix (v0.19.0-rc1).
release.yml triggers on "v*" and builds its release name from the tag, so a tag that
is not a version would publish a release named after whatever follows the v.
EOF
    exit 1
fi

# A pre-release keeps the version of the release it leads to: v0.19.0-rc1 is 0.19.0 with a
# label, and requiring the label in the source would mean a commit per release candidate.
wanted="${tag#v}"
wanted="${wanted%%-*}"

if [ "$wanted" != "$declared" ]; then
    cat >&2 <<EOF
check_version: FAIL

  tag says           ${tag}  (version ${wanted})
  ${source_file} declares  ${declared}

The firmware would report ${declared} while the release advertises ${wanted}. Every bridge
would then be offered this update forever, because the dashboard compares those two numbers.

Fix: set the defines in ${source_file} to ${wanted}, merge that, and tag the merge commit.
Never move the tag onto a build that reports a different number.
EOF
    exit 1
fi

echo "check_version: OK (${tag} matches ${source_file})"
