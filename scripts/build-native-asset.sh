#!/usr/bin/env bash
# build-native-asset.sh — prebuilt native materializer for the GitHub
# Release (TODO.restructure/28). Builds libyeptris at the given tag,
# compiles the extension from the matching yeptris-ruby tag, packs a
# platform tarball. Called by release.yml with the release version.
#
# Usage: build-native-asset.sh <version> <ruby-repo-url> [workdir]
set -euo pipefail

V="${1:?version required (X.Y.Z)}"
RUBY_REPO="${2:?ruby repo URL required}"
WORK="${3:-$(mktemp -d)}"
OUT="$WORK/yeptris-native-$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m).tar.gz"

echo "::group::Build libyeptris v$V"
# The first release of a version has no tag yet, so the publish job
# builds from its own checkout (YEPTRIS_ENGINE_SRC); the clone path
# stays for standalone/republish runs.
if [ -n "${YEPTRIS_ENGINE_SRC:-}" ] && [ -f "$YEPTRIS_ENGINE_SRC/CMakeLists.txt" ]; then
  YEPTRIS_C="$YEPTRIS_ENGINE_SRC"
  echo "engine from $YEPTRIS_C"
else
  YEPTRIS_C="$WORK/yeptris-c"
  git clone --quiet --depth 1 --branch "v$V" https://github.com/leptris/yeptris "$YEPTRIS_C"
fi
cmake -B "$WORK/yeptris-c-build" -S "$YEPTRIS_C" -G Ninja \
  -DCMAKE_BUILD_TYPE=Release -DYEPTRIS_BUILD_TESTING=OFF \
  -DYEPTRIS_BUILD_CLI=OFF -DYEPTRIS_BUILD_SHARED=ON
cmake --build "$WORK/yeptris-c-build"
echo "::endgroup::"

echo "::group::Build the extension"
git clone --quiet "$RUBY_REPO" "$WORK/yeptris-ruby"
cd "$WORK/yeptris-ruby"
LOCKSTEP="$(git tag | grep -E "^v${V//./\.}\.[0-9]+$" | sort -V | tail -1 || true)"
if [ -n "${YEPTRIS_RUBY_REF:-}" ]; then
  # reproducibility pin (scripts/repro-native-bundle.sh): an exact
  # commit/tag resolved once so both builds compile the same tree
  git checkout --quiet "$YEPTRIS_RUBY_REF"
  echo "extension from pinned $YEPTRIS_RUBY_REF"
elif [ -n "$LOCKSTEP" ]; then
  git checkout --quiet "$LOCKSTEP"
  echo "extension from $LOCKSTEP"
else
  echo "no lockstep gem tag v$V.* — extension from main"
fi
cd ext/yeptris_native
YEPTRIS_LIB_PATH="$WORK/yeptris-c-build/src/libyeptris.so" \
  YEPTRIS_SRC="$YEPTRIS_C/src" ruby extconf.rb
make
echo "::endgroup::"

echo "::group::Pack"
# The org native-layer contract (yeptris-ruby#409/#416) emits DOT-FREE
# per-minor bundles: <major>_<minor>.<ext> where ext is the platform
# DLEXT (.so on linux, .bundle on mac). yeptris-ruby's gem-namespaced
# bundles are yeptris_native_<major>_<minor>.<ext> (the Init_yeptris_
# native_<minor> symbol cannot collide with leptris's Init_native_<minor>
# under RTLD_GLOBAL), so match those names first; the older
# native_<major>_<minor> and legacy unversioned names stay as the
# fallback for older lockstep tags.
ARTIFACT=""
for f in yeptris_native_*.so yeptris_native_*.bundle native_*.so native_*.bundle native.so native.bundle; do
  [ -f "$f" ] && ARTIFACT="$f" && break
done
if [ -z "$ARTIFACT" ]; then
  echo "ERROR: no native materializer bundle found in $(pwd)" >&2
  ls -la >&2
  exit 1
fi
echo "packing $ARTIFACT"
# cwd is ext/yeptris_native here. A SOURCE_DATE_EPOCH set (the release
# train and the reproducibility proof) makes the tarball deterministic:
# sorted entries, epoch mtime, numeric 0:0 owner, gzip -n (no
# timestamp/name). GNU tar only (the release runner is Ubuntu).
if [ -n "${SOURCE_DATE_EPOCH:-}" ] && tar --version 2>/dev/null | grep -q 'GNU tar'; then
  tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner \
    -cf - "$ARTIFACT" | gzip -n > "$OUT"
else
  tar -czf "$OUT" "$ARTIFACT"
fi
echo "artifact=$OUT"
echo "::endgroup::"
