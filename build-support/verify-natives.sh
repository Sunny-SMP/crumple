#!/usr/bin/env bash
# Checks that the packaged jar loads the right native libraries on one target environment, and that
# they work. Run `./gradlew nativeTestBundle` first.
#
#   ./build-support/verify-natives.sh focal|jammy|alpine   (Linux; runs in a stock container image)
#   ./build-support/verify-natives.sh macos                (macOS; runs on the host)
#
# The Ubuntu checks mount the host's JDK into the container, so JAVA_HOME must point to a glibc
# JDK 25. Alpine installs its own (musl) JRE.
#
# On Linux x86_64, this checks the AES-NI library, and then the OpenSSL one behind it with an AES-NI
# library that doesn't load, as on a CPU without AES, and with the AES-NI library disabled in the options.

set -euo pipefail

cd "$(dirname "$0")/.." || exit 1

variant="${1:-}"
bundle="build/native-test-bundle"
main=io.papermc.crumple.verify.VerifyNatives
arch=$(uname -m)

if [ ! -d "$bundle" ]; then
  echo "$bundle not found; run ./gradlew nativeTestBundle first." >&2
  exit 1
fi

case "$variant" in
  focal)
    image=ubuntu:20.04 openssl=libssl1.1
    compress="libdeflate (Linux $arch)" cipher="OpenSSL 1.1.x (Linux $arch)" ;;
  jammy)
    image=ubuntu:22.04 openssl=libssl3
    compress="libdeflate (Linux $arch)" cipher="OpenSSL 3.x.x (Linux $arch)" ;;
  alpine)
    image=alpine:3.24
    compress="libdeflate (Linux $arch, musl)" cipher="OpenSSL 3.x.x (Linux $arch, musl)" ;;
  macos)
    java --enable-native-access=ALL-UNNAMED -cp "$bundle/*" "$main" \
      "libdeflate (macOS ARM64 / Apple Silicon)" "CommonCrypto (macOS ARM64 / Apple Silicon)"
    exit ;;
  *)
    echo "usage: $0 focal|jammy|alpine|macos" >&2
    exit 1 ;;
esac

# Empty libraries: ahead of the jar on the class path, they are found first and fail to load.
broken="build/native-test-broken-aesni"
mkdir -p "$broken/linux_x86_64"
: > "$broken/linux_x86_64/crumple-cipher-aesni.so"
: > "$broken/linux_x86_64/crumple-cipher-aesni-musl.so"

openssl_cipher="$cipher"
if [ "$arch" = x86_64 ]; then
  case "$variant" in
    alpine) cipher="AES-NI (Linux $arch, musl)" ;;
    *) cipher="AES-NI (Linux $arch)" ;;
  esac
fi

CONTAINER_ENGINE="${CONTAINER_ENGINE:-docker}"
run=("$CONTAINER_ENGINE" run --rm -v "$(pwd)/$bundle:/bundle:ro" -v "$(pwd)/$broken:/broken:ro")

# Runs in the container, with java on the PATH: <main class> <compression> <cipher> <OpenSSL cipher>
# shellcheck disable=SC2016
verify='java --enable-native-access=ALL-UNNAMED -cp "/bundle/*" "$1" "$2" "$3" \
  && java --enable-native-access=ALL-UNNAMED -cp "/broken:/bundle/*" "$1" "$2" "$4" \
  && java --enable-native-access=ALL-UNNAMED -cp "/bundle/*" "$1" "$2" "$4" no-aesni'

# The single-quoted scripts below expand their variables inside the container.
# shellcheck disable=SC2016
if [ "$variant" = alpine ]; then
  "${run[@]}" "$image" sh -c \
    "apk add --no-cache -q openjdk25-jre-headless && $verify" \
    sh "$main" "$compress" "$cipher" "$openssl_cipher"
else
  if [ -z "${JAVA_HOME:-}" ] || [ ! -x "$JAVA_HOME/bin/java" ]; then
    echo "JAVA_HOME must point to a JDK 25 for the $variant check." >&2
    exit 1
  fi
  "${run[@]}" -v "$JAVA_HOME:/opt/java:ro" -e DEBIAN_FRONTEND=noninteractive "$image" sh -c \
    'apt-get update -qq && apt-get install -y -qq --no-install-recommends "$0" > /dev/null \
      && PATH="/opt/java/bin:$PATH" && '"$verify" \
    "$openssl" "$main" "$compress" "$cipher" "$openssl_cipher"
fi
