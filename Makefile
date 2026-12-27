# PORT is optional: make flash PORT=/dev/ttyACM0
.PHONY: setup build flash monitor server demo aircraft-db test test-board lint clean

setup:
	scripts/setup.sh

build:
	scripts/build.sh

flash:
	scripts/flash.sh $(PORT)

monitor:
	scripts/monitor.sh $(PORT)

# Needs server/config/config.yaml
server: server/node_modules
	cd server && node src/main.js

# Made-up traffic: no config, receiver or internet needed
demo: server/node_modules
	cd server && node src/main.js --config config/config.example.yaml --replay synthetic

aircraft-db:
	scripts/fetch-aircraft-db.sh

test: server/node_modules
	cd server && npm test
	node --test firmware/test_host/config.test.mjs

server/node_modules: server/package-lock.json
	cd server && npm ci
	touch $@

test-board:
	python3 firmware/test_board/usb_config.py

lint:
	shellcheck -x -P scripts scripts/*.sh

clean:
	rm -rf firmware/build
