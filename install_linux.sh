#!/bin/sh
set -e
cd -- "$(dirname -- "$0")"
cmake --preset linux -DCMAKE_INSTALL_PREFIX=/usr/local
cmake --build --preset linux --target impulse-runtime
sudo cmake --install build/linux
