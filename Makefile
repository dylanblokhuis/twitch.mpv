# The main deliverable is the Windows x64 player. Set JOBS to cap compilation.
JOBS ?= 4
export JOBS
.PHONY: windows windows-deps windows-tests compile-commands test-windows live-windows package-windows \
        package-source package-gpu-check \
        macos test-macos live-macos package-macos test

windows: windows-deps
	+$(MAKE) -f windows/build.mk -j$(JOBS) player

windows-deps:
	./scripts/build-windows-deps.sh

windows-tests: windows-deps
	+$(MAKE) -f windows/build.mk -j$(JOBS) tests

compile-commands: windows-deps
	+$(MAKE) -f windows/build.mk compile-commands

test test-windows: windows-tests
	./scripts/run-windows-tests.sh

live-windows: windows-tests
	./scripts/run-windows-tests.sh --live "$(CHANNEL)"

package-windows: windows
	python3 scripts/package-windows.py

package-source: windows-deps
	python3 scripts/package-windows.py source

package-gpu-check: windows-tests
	python3 scripts/package-windows.py check

macos:
	./scripts/build-macos.sh

test-macos: macos
	./scripts/test-macos.sh

live-macos: macos
	@test -n "$(CHANNEL)" || { echo 'Pass a live Twitch login with CHANNEL=channel_name.' >&2; exit 2; }
	./scripts/test-macos.sh "$(CHANNEL)"

package-macos: macos
	ditto -c -k --keepParent --norsrc build/twitch.mpv.app build/twitch.mpv-macos.zip
