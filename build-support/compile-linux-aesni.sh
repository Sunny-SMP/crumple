#!/bin/bash

if [ "$(uname -m)" != "x86_64" ]; then
  echo "The AES-NI library is only for x86_64, not $(uname -m)" >&2
  exit 1
fi

if [ ! "$CC" ]; then
  export CC=gcc
fi

# Determine if we are on musl libc or glibc
suffix=""
if ldd --version 2>&1 | grep -q musl; then
  suffix="-musl"
fi

CFLAGS="-O2 -I$JAVA_HOME/include/ -I$JAVA_HOME/include/linux/ -fPIC -shared -Wl,-z,noexecstack -Wall -Werror -fomit-frame-pointer"
mkdir -p src/main/resources/linux_x86_64
$CC $CFLAGS src/main/c/jni_util.c src/main/c/jni_cipher_aesni.c \
    -o src/main/resources/linux_x86_64/crumple-cipher-aesni$suffix.so
