#!/bin/sh
# Builds a release and installs it under /opt/breakstorm with systemd units.
# nginx is left to a person: see deploy/nginx-breakstorm.conf.
set -eu
cd "$(dirname "$0")/.."
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
ninja -C build-release breakstorm bsdemand bsload bstests
./build-release/bstests >/dev/null
install -d /opt/breakstorm/bin /opt/breakstorm/data /opt/breakstorm/web /opt/breakstorm/tools
install -m 755 build-release/breakstorm build-release/bsdemand build-release/bsload /opt/breakstorm/bin/
install -m 644 data/catalog_live.json data/catalog_demo.json /opt/breakstorm/data/
rm -f /opt/breakstorm/web/*
install -m 644 web/* /opt/breakstorm/web/
install -m 644 tools/showrunner.py /opt/breakstorm/tools/
install -m 644 deploy/breakstorm.service deploy/bsdemand.service deploy/bsshow.service /etc/systemd/system/
systemctl daemon-reload
systemctl enable bsdemand breakstorm bsshow
systemctl restart bsdemand breakstorm bsshow
systemctl --no-pager status breakstorm | head -5
