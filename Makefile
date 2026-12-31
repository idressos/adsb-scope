# SPDX-FileCopyrightText: 2026 Ioannis Dressos
# SPDX-License-Identifier: Apache-2.0

# PORT is optional: make flash PORT=/dev/ttyACM0
.PHONY: setup build flash publish crash monitor server install-server soak-report demo aircraft-db test test-board lint clean

setup:
	scripts/setup.sh

build:
	scripts/build.sh

flash:
	scripts/flash.sh $(PORT)

# Offer this build to boards over the network; they install it within the hour
publish:
	scripts/publish.sh

crash:
	scripts/crash.sh $(PORT)

monitor:
	scripts/monitor.sh $(PORT)

# Needs server/config/config.yaml
server: server/node_modules
	cd server && node src/main.js

install-server: server/node_modules
	scripts/install-server.sh

soak-report:
	@node scripts/soak-report.mjs

# Made-up traffic: no config, receiver or internet needed
demo: server/node_modules
	cd server && node src/main.js --config config/config.example.yaml --replay synthetic

aircraft-db:
	scripts/fetch-aircraft-db.sh

test: server/node_modules
	cd server && npm test
	node --test firmware/test_host/*.test.mjs

server/node_modules: server/package-lock.json
	cd server && npm ci
	touch $@

test-board:
	python3 firmware/test_board/usb_config.py

lint:
	shellcheck -x -P scripts scripts/*.sh

clean:
	rm -rf firmware/build
