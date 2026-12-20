#!/usr/bin/env bash
# Clone or refresh the external code adi_daw reads and links against.
#
#   bash adi_daw/tools/fetch_external.sh              everything, ~930MB
#   bash adi_daw/tools/fetch_external.sh --build-only just what the build links
#   bash adi_daw/tools/fetch_external.sh --third-party-only
#
# Both target directories are gitignored: each clone is its own git repo, the
# same arrangement as VST-ADI/vital. Submodules are NOT fetched by default --
# none of the reference repos needs to build for us to read it -- and an entry
# that genuinely needs one says `submodules` in a seventh column. libpd needs
# pure-data (the DSP itself); Link needs its pinned standalone Asio.
#
# The licence boundary these two directories encode is not cosmetic. See
# docs/EXTERNAL-CODE.md before copying a single line out of reference/.
#
# ---------------------------------------------------------------------------
# third_party/ is PINNED; reference/ is not. This is deliberate (ADR-0024).
#
# third_party/ is compiled into our binaries and its headers decide our struct
# layouts, so "what did we build against" has to be answerable from a commit
# hash and nothing else. Every entry carries a tag AND the commit that tag
# pointed at when it was pinned, and the fetch is verified against that commit:
# a tag is a mutable ref, so matching the tag name alone proves nothing.
#
# reference/ is read for design and never compiled. Pinning it would defeat its
# purpose -- the point of having Ardour and Zrythm on disk is to see what they
# do NOW. Nothing in reference/ can affect a build, so nothing in reference/
# needs to be reproducible.
# ---------------------------------------------------------------------------

set -euo pipefail

cd "$(dirname "$0")/.."

WANT_REFERENCE=1
WANT_ALL_THIRD_PARTY=1
WANT_JUCE=0
case "${1:-}" in
    --build-only)        WANT_REFERENCE=0; WANT_ALL_THIRD_PARTY=0 ;;
    --with-juce)         WANT_REFERENCE=0; WANT_ALL_THIRD_PARTY=0; WANT_JUCE=1 ;;
    --third-party-only)  WANT_REFERENCE=0 ;;
    "")                  ;;
    *) echo "unknown option: $1" >&2
       echo "usage: $0 [--build-only | --with-juce | --third-party-only]" >&2; exit 2 ;;
esac

mkdir -p third_party
if [ "$WANT_REFERENCE" = 1 ]; then mkdir -p reference; fi

# repo                          dir         licence   tag       commit that tag pointed at            role
#
# `role` is build|later|juce.
#   build  the CMake tree links it today; CI fetches exactly these with
#          --build-only.
#   later  pinned and ready, not yet linked.
#   juce   fetched only by --with-juce. JUCE is ~800MB and ADI_WITH_JUCE is OFF
#          by default (ADR-0036 keeps adi_core and all ten suites buildable with
#          no JUCE present at all), so pulling it into every CI leg would cost
#          every ABI a large clone to build something none of them build.
# Moving a pin is a reviewed change, not a refresh: see ADR-0024.
THIRD_PARTY=(
  # Musical tempo/phase sync only; the SDK pins standalone Asio by gitlink.
  "Ableton/link link GPL-2.0-or-later Link-4.1.1 5ba907ae027a8c2ec8824463e37296dcefc5e9be build submodules"
  "xiph/flac flac BSD-3-Clause 1.5.0 1507800de4b70e21be71f38caa0d9079d0bc6e45 build"
  # Public headers only: independent ABI shims dynamically load Linux AAC.
  "FFmpeg/FFmpeg ffmpeg6 LGPL-2.1-or-later n6.1.3 01d3f764f79b2f571174a4cec855e651258f20ec build headers"
  "FFmpeg/FFmpeg ffmpeg7 LGPL-2.1-or-later n7.1.5 3a0867c2bfda4a4d4309ca1a8cbdc6175e67f587 build headers"
  "libsndfile/libsamplerate libsamplerate BSD-2-Clause 0.2.2 c96f5e3de9c4488f4e6c97f59f5245f22fda22f7 build"
  # ADR-0226: compile just the approved beat-tracking subset; Mixxx has the short-window tracker.
  "c4dm/qm-dsp qm-dsp GPL-2.0-or-later qm-vamp-plugins-v1.8.0 4d2a4a4e0c2dd0ddf07bf9d2a224ded912712714 build"
  "mixxxdj/mixxx mixxx-warp GPL-2.0-or-later - 902cfc2543d7ef65bda1678e6f3c3e98be4aa39d build"
  "JuliaStrings/utf8proc utf8proc MIT v2.11.3 e5e799221b45bbb90f5fdc5c69b6b8dfbf017e78 build"
  # Read-only sample tags; the gitlink pins UTF8-CPP used by the parser.
  "taglib/taglib taglib LGPL-2.1-or-MPL-1.1 v2.3.2 deadc2990767dfbda0701e0ab35fdeea653db08f build submodules"
  "BLAKE3-team/BLAKE3          BLAKE3      CC0-1.0/Apache-2.0 1.8.7 f3149ec5bb5449af877ba20377a11008ff499fa2 build"
  "mackron/dr_libs             dr_libs     Unlicense/MIT-0 wav-0.14.6 35b5c392cc15456736c440a68dbe073178bbffe0 build"
  "xiph/ogg                    ogg         BSD-3-Clause v1.3.6   be05b13e98b048f0b5a0f5fa8ce514d56db5f822  build"
  "xiph/vorbis                 vorbis      BSD-3-Clause v1.3.7   0657aee69dec8508a0011f47f3b69d7538e9d262  build"
  "richgel999/miniz            miniz       MIT       3.1.2     77d0dce8627735138c51770d1799a1ef48f2117d build"
  # SQLite 3.55.0 official amalgamation, verified by its published SHA3-256 from sqlite.org/download.html.
  "https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip sqlite Public-Domain 3.55.0 d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214 build archive"
  # C++ RAII wrapper linked against our pinned SQLite target above (SQLITECPP_INTERNAL_SQLITE=OFF).
  "SRombauts/SQLiteCpp          SQLiteCpp   MIT       3.4.0     df0a28ca9733f687ab7ce77f070c0df84368a45e  build"
  "nlohmann/json                json        MIT       v3.12.0   55f93686c01528224f448c19128836e7df245f72  build"
  "yhirose/cpp-httplib          cpp-httplib MIT       v0.64.0   24e58ce5b25d55045af4cd6f463e83a8082fbe6b build"
  "breakfastquay/rubberband     rubberband  GPL-2.0-or-later v4.0.0 1d95888bec3ae0a17c0c4af791810d5a63f6bc35 build"
  "bungee-audio-stretch/bungee  bungee      MPL-2.0   v2.4.30   8cb6977d0c1a1b411ac320493b3c7f5182ed2d22  later"
  "DNedic/lockfree              lockfree    MIT       3.0.1     ae6c4df124536218b0b1adfc21ab4921810a00a5  later"
  "free-audio/clap              clap        MIT       1.2.10    195b42a004144fab0b3cf95e9c067187d15365b7  build"
  # Preserve the authored EQ's static-target SIMD/FFT evaluation. A dependency
  # update requires rerunning its strict extraction comparisons.
  "google/highway               highway     Apache-2.0 1.4.0    2607d3b5b0113992fe84d3848859eae13b3b52c1  build"
  # libpd has a required submodule: pure-data
  # IS the DSP -- libpd without it is a wrapper around nothing. Its commit is
  # fixed by libpd's own tree, so the pin below still answers "what did we build
  # against" with one hash. ADR-0035, ADR-0183.
  "libpd/libpd                  libpd       BSD-3-Clause 0.16.1 ba0dc63262901d658af8bbda5e619a60fa975e78  build submodules"
  "baconpaul/airwin2rack        airwin2rack MIT       -         b6eef0af60cd32641b09837096e41bbcdb030341  build"
  # pthreads4w 3.0.0, for the Pd tier on Windows (ADR-0192 d5). Pd threads with
  # pthreads and MSVC ships no implementation, so without this libpd's own
  # CMakeLists refuses to configure and ADI_WITH_PD stays off.
  #
  # PINNED BY COMMIT, tag "-", like airwin2rack and for the same reason: the
  # 3.0.0 release line lives on the branch `version_3` and was never tagged.
  #
  # AND PINNED ON A MIRROR, which is the part to check rather than trust.
  # Upstream is SourceForge (`https://git.code.sf.net/p/pthreads4w/code`) and
  # this script clones from GitHub. The commit below was read off BOTH on
  # 2026-09-27 and they are the same object -- `git ls-remote` gives
  # 8c1d612b... for refs/heads/version_3 at SourceForge and at this mirror. So
  # the pin is upstream's own commit, reached through a mirror, not a fork's
  # idea of it. Re-check that equality before ever moving this pin.
  "jwinarske/pthreads4w         pthreads4w  Apache-2.0 -         8c1d612b376333619c564ef8dadd2410b9ae0563  build"
  # PFFFT, for the analyser's spectrum (ADR-0195 d5) and the overlay's worker.
  #
  # PINNED AT THE COMMIT BUNGEE USES, deliberately. bungee -- the warp engine
  # ADR-0188 d2 chose -- carries PFFFT as a submodule, so when warp lands ADI
  # links this FFT anyway. A second one, hand-written or otherwise, would be two
  # FFTs in one program: the same mistake as two definitions of masking. Read
  # off bungee's own tree at its pinned commit, `submodules/pffft` is
  # 02fe7715..., which Bitbucket resolved as refs/tags/v1.0.0^{}.
  #
  # NOW PINNED ON A MIRROR, as pthreads4w is, and for a reason that is not ours:
  # on 8 December 2026 Bitbucket deactivated the upstream workspace
  # (bitbucket.org/jpommier/pffft: "deactivated due to inactivity", HTTP 403 to
  # every clone), so every CI run stopped at this row. bungee's own organisation
  # keeps a copy, and on 9 December `git ls-remote` there gave
  # refs/tags/v1.0.0^{} = 02fe7715a5bf8bfd914681c53429600f94e0f536: the very
  # commit read off bungee's tree above, so the same object, not a fork's idea
  # of it. The pin did not move. If upstream comes back, check the same
  # equality there before moving the URL back. Nothing here reaches into bungee's
  # submodule -- a dependency two levels down that nobody fetched is not a pin.
  "bungee-audio-stretch/pffft   pffft       PFFFT/FFTPACK-BSD v1.0.0 02fe7715a5bf8bfd914681c53429600f94e0f536  build"
  "juce-framework/JUCE          JUCE        AGPL-3.0  9.0.7     ae9ad0d7bc5f7a96d11c69b23c1560132aadb99a  juce"
)

# NOTE: helio is helio-fm/helio-sequencer, NOT Ahornberg/helio-workstation --
# that fork has been stale since January 2022.
# NOTE: zrythm is AGPL-3.0. Since ADR-0138 its code may be copied with
# attribution, making the copying project AGPLv3. See docs/EXTERNAL-CODE.md.
REFERENCE=(
  "Conceptual-Machines/magda-core         magda-core          GPL-3.0"
  "Tracktion/tracktion_engine             tracktion_engine    GPL-3.0-or-later/commercial"
  "Ardour/ardour                          ardour              GPL-2.0-or-later"
  "helio-fm/helio-sequencer               helio-sequencer     GPL-3.0"
  "zrythm/zrythm                          zrythm              AGPL-3.0  READ-ONLY"
  "storytold/soundcraft                   soundcraft          MIT-OR-Apache-2.0"
  "storytold/filmcraft                    filmcraft           MIT-OR-Apache-2.0"
  "audacity/audacity                      audacity            GPL-3.0/GPL-2.0-or-later"

  # --- DSP references for the plugin roadmap (ADR-0093) ---------------------
  # Each is here for ONE piece of maths; the comment says which. Two of these
  # replace what was asked for by name, because the name did not hold the maths:
  #   * lsp-plugins is a META-repo -- a 660 KB build index with no DSP in it at
  #     all. The limiter core, oversampler and true-peak meter live in
  #     lsp-dsp-units; the modes and lookahead logic in lsp-plugins-limiter.
  #   * ChowCentaur (jatinchowdhury18/KlonCentaur) contains NO ADAA. Its clipper
  #     is a wave-digital-filter diode pair. The ADAA maths is in the ADAA repo
  #     (the derivations) and chowdsp_utils (the production waveshapers). Both
  #     are fetched; KlonCentaur stays, for what it actually is.
  "lsp-plugins/lsp-dsp-units              lsp-dsp-units       LGPL-3.0-or-later"
  "lsp-plugins/lsp-plugins-limiter        lsp-plugins-limiter LGPL-3.0-or-later"
  "Sakhnovkrg/vitOTTx                     vitOTTx             GPL-3.0"
  "jatinchowdhury18/ADAA                  ADAA                BSD-3-Clause"
  "Chowdhury-DSP/chowdsp_utils            chowdsp_utils       per-module; waveshapers GPL-3.0"
  "jatinchowdhury18/KlonCentaur           KlonCentaur         BSD-3-Clause"
  "JDSherbert/Audio-Soft-Clip-Distortion  Audio-Soft-Clip-Distortion  MIT"
)

# --- pinned: third_party/ ---------------------------------------------------

# NOT EVERY UPSTREAM IS ON GITHUB. A repo field containing "://" is taken as the
# whole URL; anything else is a GitHub path, which is what every row is today.
# PFFFT's upstream was Bitbucket and was read from there until that workspace
# was deactivated (8 December 2026); it now comes from a GitHub copy proven to
# hold the same commit, as the pthreads4w row is.
repo_url() {
    case "$1" in
        *://*) printf '%s' "$1" ;;
        *)     printf 'https://github.com/%s.git' "$1" ;;
    esac
}

# --- one download: three tries, a time limit, and git's own error ------------
#
# A download can fail on a passing network fault, and it can hang. Before
# 30 November only the fetch by commit was tried again; a failed clone or tag
# fetch was thrown away ("2>/dev/null || true") and showed up later as "not at
# its pinned commit", with no word about why. And no download had a time limit:
# a stalled one held its runner until the job's own limit, six hours on a job
# that had none.
#
# ADI_FETCH_TIME_LIMIT is the limit for ONE try, in seconds. Ten minutes: on a
# runner the whole --with-juce fetch, every row of it, takes under one.
FETCH_TIME_LIMIT="${ADI_FETCH_TIME_LIMIT:-600}"

# run_limited <seconds> <command...>: the command's own exit code, or 124 when
# it was still running at the limit and was stopped. Written out here because
# macOS has no `timeout` program.
run_limited() {
    local limit=$1 pid ticks=0
    shift
    "$@" &
    pid=$!
    while kill -0 "$pid" 2>/dev/null; do
        if [ "$ticks" -ge $((limit * 5)) ]; then
            kill "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
            return 124
        fi
        sleep 0.2
        ticks=$((ticks + 1))
    done
    wait "$pid"
}

# net_git <what it is, for the message> <git arguments...>
# Runs git up to three times, five seconds apart, each try under the time
# limit. Returns 0 as soon as a try passes. When all three fail it prints
# git's error from the last try to stderr and returns 1; the caller decides
# whether that stops the script. A caller that clones sets net_clean to the
# folder a failed try leaves behind, so the next try starts clean.
net_git() {
    local what=$1 try rc log
    shift
    log="$(mktemp)"
    for try in 1 2 3; do
        rc=0
        run_limited "$FETCH_TIME_LIMIT" git "$@" >"$log" 2>&1 || rc=$?
        if [ "$rc" = 0 ]; then
            rm -f "$log"
            return 0
        fi
        if [ "$try" != 3 ]; then
            if [ -n "${net_clean:-}" ]; then rm -rf "$net_clean" 2>/dev/null || true; fi
            sleep 5
        fi
    done
    {
        if [ "$rc" = 124 ]; then
            printf '\n  %s failed three times; the last try passed its time limit of %s seconds:\n' "$what" "$FETCH_TIME_LIMIT"
        else
            printf '\n  %s failed three times (git exit %s):\n' "$what" "$rc"
        fi
        cat "$log"
        echo
    } >&2
    rm -f "$log"
    return 1
}

fetch_pinned() {
    local repo dir lic tag want role sub path net_clean=""
    read -r repo dir lic tag want role sub <<<"$1"
    path="third_party/$dir"

    if [ "$role" = juce ] && [ "$WANT_JUCE" = 0 ] && [ "$WANT_ALL_THIRD_PARTY" = 0 ]; then
        printf '  %-18s skipped       (needs --with-juce)\n' "$dir"
        return 0
    fi
    if [ "$WANT_ALL_THIRD_PARTY" = 0 ] && [ "$role" != build ] && [ "$role" != juce ]; then
        printf '  %-18s skipped       (--build-only; role=%s)\n' "$dir" "$role"
        return 0
    fi

    if [ "$sub" = archive ]; then
        local py=""
        for cand in python3 python; do
            if "$cand" -c "import hashlib, zipfile" 2>/dev/null; then py="$cand"; break; fi
        done
        if [ -z "$py" ]; then
            echo "FATAL: python3/python with hashlib and zipfile is required to verify $dir archive" >&2
            exit 1
        fi
        if [ -f "$path/.pin" ] && [ "$(cat "$path/.pin" 2>/dev/null)" = "$want" ] &&
           [ -f "$path/sqlite3.c" ] && [ -f "$path/sqlite3.h" ]; then
            printf '  %-18s checking...   %s  %-9s [%s]\n' "$dir" "${want:0:9}" "$tag" "$lic"
            return 0
        fi
        printf '  %-18s downloading.. ' "$dir"
        local tmpzip tmpdir rc got
        tmpzip="$(mktemp)"
        tmpdir="$(mktemp -d)"
        rc=1
        for try in 1 2 3; do
            if run_limited "$FETCH_TIME_LIMIT" curl -fsSL -o "$tmpzip" "$repo" 2>/dev/null; then
                rc=0; break
            fi
            [ "$try" != 3 ] && sleep 5
        done
        if [ "$rc" != 0 ]; then
            rm -rf "$tmpzip" "$tmpdir"
            printf 'FAILED\n'
            echo "FATAL: download of $repo failed three times." >&2
            exit 1
        fi
        got="$("$py" -c 'import hashlib, sys; print(hashlib.sha3_256(open(sys.argv[1], "rb").read()).hexdigest())' "$tmpzip")"
        if [ "$got" != "$want" ]; then
            rm -rf "$tmpzip" "$tmpdir"
            printf 'MISMATCH\n'
            echo "FATAL: $repo SHA3-256 mismatch (pinned $want, fetched $got)." >&2
            exit 1
        fi
        "$py" - "$tmpzip" "$tmpdir" <<'PY'
import os, pathlib, sys, zipfile
zip_path, out_dir = sys.argv[1], pathlib.Path(sys.argv[2])
with zipfile.ZipFile(zip_path) as zf:
    for info in zf.infolist():
        if info.is_dir():
            continue
        parts = pathlib.PurePosixPath(info.filename).parts
        if len(parts) < 2 or any(p in ("", ".", "..") for p in parts):
            raise SystemExit(f"unsafe archive member: {info.filename}")
        rel = pathlib.Path(*parts[1:])
        target = out_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        with zf.open(info) as src, open(target, "wb") as dst:
            dst.write(src.read())
PY
        rm -f "$tmpzip"
        printf '%s\n' "$want" >"$tmpdir/.pin"
        rm -rf "$path"
        mv "$tmpdir" "$path"
        printf '%s  %-9s [%s]\n' "${got:0:9}" "$tag" "$lic"
        return 0
    fi

    # ADR-0174: an upstream with no tag at the version we need (airwin2rack's
    # newest tag predates Console9) is pinned by commit alone, tag "-", and
    # fetched by that commit. There the commit is the source and the
    # assertion below only proves the fetch worked -- the one exception to
    # the rule that follows, taken because the alternative is no pin at all.
    #
    # Otherwise checkout is always BY TAG, never by the pinned commit. Checking
    # out the pinned commit directly would force the tree to the right bytes
    # and make the assertion below tautological -- it would paper over a moved
    # tag instead of reporting it, which is the one thing this function exists
    # for. The commit is the assertion, not the source.
    if [ "$tag" = "-" ]; then
        printf '  %-18s by commit...  ' "$dir"
        if [ "$(git -C "$path" rev-parse HEAD 2>/dev/null || echo none)" != "$want" ]; then
            [ -d "$path/.git" ] || { git init -q "$path" && git -C "$path" remote add origin "$(repo_url "$repo")"; }
            # A failed download is not fatal here: net_git has printed why, and
            # the mismatch check below then stops the script, so its message
            # is not the only trace of a failed download.
            if net_git "fetch of $repo at $want" -C "$path" fetch --depth 1 -q origin "$want"; then
                git -C "$path" -c advice.detachedHead=false checkout -q --detach FETCH_HEAD 2>/dev/null || true
            fi
        fi
    elif [ -d "$path/.git" ]; then
        printf '  %-18s checking...   ' "$dir"
        if [ "$(git -C "$path" rev-parse HEAD 2>/dev/null || echo none)" != "$want" ]; then
            if net_git "fetch of $repo at tag $tag" -C "$path" fetch --depth 1 -q --force origin \
                    "refs/tags/$tag:refs/tags/$tag"; then
                git -C "$path" -c advice.detachedHead=false \
                    checkout -q --detach "refs/tags/$tag" 2>/dev/null || true
            fi
        fi
    else
        printf '  %-18s cloning...    ' "$dir"
        # Only a folder this clone made is removed between tries: one that was
        # here before, with no .git in it, is somebody's and stays.
        [ -e "$path" ] || net_clean="$path"
        if [ "$sub" = headers ]; then
            net_git "clone of $repo at tag $tag" clone --filter=blob:none --sparse --depth 1 --branch "$tag" \
                -c advice.detachedHead=false -q "$(repo_url "$repo")" "$path" || true
        else
            net_git "clone of $repo at tag $tag" clone --depth 1 --branch "$tag" -c advice.detachedHead=false -q \
                "$(repo_url "$repo")" "$path" || true
        fi
        net_clean=""
    fi

    # Choosing the header folders downloads their files, so it is a download
    # like the others. A failure here stops the script: the pin line below
    # would otherwise read OK over folders that are not there.
    if [ "$sub" = headers ] && [ -d "$path/.git" ]; then
        net_git "header download of $repo" -C "$path" sparse-checkout set --no-cone \
            '/libavcodec/*.h' '/libavutil/*.h' /COPYING.LGPLv2.1 /LICENSE.md || exit 1
    fi

    # A submodule is fetched only where the table asks. Shallow, like the parent:
    # the gitlink in the parent's tree names the exact commit, so depth 1 still
    # lands on it.
    # A failed update must stop the script, not leave a stale or missing
    # submodule behind a pin line that reads OK.
    if [ "$sub" = submodules ] && [ -d "$path/.git" ]; then
        net_git "submodule download of $repo" -C "$path" submodule update --init --depth 1 --recursive -q || exit 1
    fi

    # A tag is a mutable ref. Matching the tag name proves nothing about the
    # bytes; only the commit does. If upstream re-points a tag, this is where
    # we find out -- loudly, and before anything is compiled.
    local got
    got="$(git -C "$path" rev-parse HEAD 2>/dev/null || echo unavailable)"
    if [ "$got" != "$want" ]; then
        printf 'MISMATCH\n'
        echo >&2
        echo "FATAL: $repo is not at its pinned commit." >&2
        echo "  pinned : $want   (tag $tag)" >&2
        echo "  fetched: $got" >&2
        echo >&2
        echo "Either upstream moved the tag, or someone edited this table without" >&2
        echo "updating the commit beside it. Do not 'fix' this by copying the new" >&2
        echo "hash in -- moving a pin is a reviewed change. See ADR-0024." >&2
        exit 1
    fi
    # The parent's commit pins its submodules by gitlink; verify they sit there
    # ('-' uninitialised, '+' at another commit, 'U' conflicted).
    if [ "$sub" = submodules ] && git -C "$path" submodule status --recursive | grep -q '^[-+U]'; then
        printf 'MISMATCH\n'
        echo "FATAL: $repo submodules are not at the gitlinks of its pinned commit:" >&2
        git -C "$path" submodule status --recursive >&2
        exit 1
    fi
    printf '%s %s  %-9s [%s]\n' "${got:0:9}" "$(git -C "$path" log -1 --format='%cs')" "$tag" "$lic"
}

# LAME publishes this release as a source archive. A mirror is usable only
# when its complete bytes agree with the reviewed archive SHA-256.
fetch_lame_archive() (
    local path=third_party/lame-3.100
    local digest=ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e
    if [ -f "$path/include/lame.h" ] && [ -f "$path/.archive-sha256" ] &&
       [ "$(cat "$path/.archive-sha256")" = "$digest" ]; then
        printf '  %-18s 3.100 [LGPL-2.0-or-later, SHA-256 pinned]\n' lame
        exit 0
    fi
    if [ -e "$path" ]; then
        echo "FATAL: $path exists without the reviewed LAME archive hash" >&2
        exit 1
    fi
    local stage actual
    stage=$(mktemp -d third_party/.lame-3.100.XXXXXX)
    trap 'rm -rf -- "$stage"' EXIT
    if ! curl --fail --silent --show-error --location --max-time 90 \
        'https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz' -o "$stage/release.tar.gz"; then
        curl --fail --silent --show-error --location --max-time 90 \
            'https://download.videolan.org/pub/contrib/lame/lame-3.100.tar.gz' -o "$stage/release.tar.gz"
    fi
    if command -v sha256sum >/dev/null 2>&1; then
        actual=$(sha256sum "$stage/release.tar.gz")
    else
        actual=$(shasum -a 256 "$stage/release.tar.gz")
    fi
    if [ "${actual%% *}" != "$digest" ]; then
        echo "FATAL: unexpected LAME archive SHA-256" >&2
        exit 1
    fi
    tar -xzf "$stage/release.tar.gz" -C "$stage"
    printf '%s\n' "$digest" > "$stage/lame-3.100/.archive-sha256"
    mv "$stage/lame-3.100" "$path"
    printf '  %-18s 3.100 [LGPL-2.0-or-later, SHA-256 pinned]\n' lame
)

# --- unpinned: reference/ ---------------------------------------------------
fetch_floating() {
    local repo dir lic path
    read -r repo dir lic <<<"$1"
    path="reference/$dir"

    if [ -d "$path/.git" ]; then
        printf '  %-18s refreshing... ' "$dir"
        git -C "$path" fetch --depth 1 origin -q
        git -C "$path" reset --hard -q "origin/$(git -C "$path" rev-parse --abbrev-ref origin/HEAD | sed 's|^origin/||')" 2>/dev/null \
            || git -C "$path" reset --hard -q FETCH_HEAD
    else
        printf '  %-18s cloning...    ' "$dir"
        git clone --depth 1 --single-branch -q "$(repo_url "$repo")" "$path"
    fi
    printf '%s  [%s]\n' "$(git -C "$path" log -1 --format='%h %cs')" "$lic"
}

echo "third_party/ -- linked and shipped, PINNED (ADR-0024):"
for e in "${THIRD_PARTY[@]}"; do fetch_pinned "$e"; done
fetch_lame_archive

if [ "$WANT_REFERENCE" = 1 ]; then
    echo
    echo "reference/ -- read only, never on the include path, deliberately unpinned:"
    for e in "${REFERENCE[@]}"; do fetch_floating "$e"; done
fi

echo
echo "Sizes:"
du -sh third_party 2>/dev/null || true
if [ "$WANT_REFERENCE" = 1 ]; then du -sh reference 2>/dev/null || true; fi
echo "Licence boundary: docs/EXTERNAL-CODE.md"
