#!/bin/sh
# Builds a release and installs it under /opt/breakstorm with systemd units.
# nginx is left to a person: see deploy/nginx-breakstorm.conf.
set -eu
cd "$(dirname "$0")/.."
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build-release breakstorm bsdemand bstests
./build-release/bstests >/dev/null
install -d /opt/breakstorm/bin /opt/breakstorm/data /opt/breakstorm/web
install -m 755 build-release/breakstorm build-release/bsdemand /opt/breakstorm/bin/
install -m 644 data/catalog_live.json /opt/breakstorm/data/
install -m 644 web/index.html web/storm.json /opt/breakstorm/web/
install -m 644 deploy/breakstorm.service deploy/bsdemand.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable --now bsdemand breakstorm
systemctl --no-pager status breakstorm | head -5
