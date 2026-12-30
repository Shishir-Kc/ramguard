CFLAGS = -O2 -Wall -Wextra

ramguard: ramguard.c

test: ramguard
	./test.sh

install: ramguard
	install -Dm755 ramguard $(HOME)/.local/bin/ramguard
	install -Dm644 ramguard.service $(HOME)/.config/systemd/user/ramguard.service
	systemctl --user daemon-reload
	systemctl --user enable ramguard
	systemctl --user restart ramguard

.PHONY: test install
