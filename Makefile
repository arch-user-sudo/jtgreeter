.POSIX:
.SUFFIXES:

include config.mk

# wayland-server/wlroots deps for greeter mode, wayland-client for lockscreen mode
PKGS = wayland-server wayland-client xkbcommon libinput pixman-1 libdrm egl gbm glesv2 \
       libudev libseat libdisplay-info libliftoff cairo pangocairo pango harfbuzz glib-2.0

CFLAGS += $(shell $(PKG_CONFIG) --cflags $(PKGS)) -I. -Ibuild/proto
LDFLAGS += $(shell $(PKG_CONFIG) --libs $(PKGS)) -lm -lpam -lrt -lpthread

WAYLAND_SCANNER ?= wayland-scanner
WAYLAND_PROTOCOLS := $(shell $(PKG_CONFIG) --variable=pkgdatadir wayland-protocols)
PAMDIR = $(DESTDIR)$(SYSCONFDIR)/pam.d

PROTO_GEN_DIR = build/proto

CLIENT_PROTOS = \
	$(PROTO_GEN_DIR)/ext-session-lock-v1-client-protocol.h \
	$(PROTO_GEN_DIR)/ext-session-lock-v1-protocol.c

SRCS = jtgreeter.c

all: jtgreeter jtgreeterctl

$(PROTO_GEN_DIR)/ext-session-lock-v1-client-protocol.h: $(WAYLAND_PROTOCOLS)/staging/ext-session-lock/ext-session-lock-v1.xml
	@mkdir -p $(PROTO_GEN_DIR)
	$(WAYLAND_SCANNER) client-header $< $@

$(PROTO_GEN_DIR)/ext-session-lock-v1-protocol.c: $(WAYLAND_PROTOCOLS)/staging/ext-session-lock/ext-session-lock-v1.xml
	@mkdir -p $(PROTO_GEN_DIR)
	$(WAYLAND_SCANNER) private-code $< $@

jtgreeter: $(SRCS) wlroots.c $(CLIENT_PROTOS)
	@mkdir -p build
	$(CC) $(CFLAGS) -o $@ $(SRCS) \
		$(PROTO_GEN_DIR)/ext-session-lock-v1-protocol.c \
		$(LDFLAGS)

jtgreeterctl: jtgreeterctl.c
	$(CC) $(CFLAGS) -o $@ jtgreeterctl.c $(LDFLAGS)

install: jtgreeter jtgreeterctl
	install -Dm755 jtgreeter $(DESTDIR)$(BINDIR)/jtgreeter
	install -Dm755 jtgreeterctl $(DESTDIR)$(BINDIR)/jtgreeterctl
	@install -d -m 0777 $(DESTDIR)/etc/jt; \
	if [ ! -f $(DESTDIR)/etc/jt/accent.conf ]; then printf '%s\n' '#E8A03C' > $(DESTDIR)/etc/jt/accent.conf; fi; \
	chmod 0666 $(DESTDIR)/etc/jt/accent.conf 2>/dev/null || true; \
	if [ ! -f $(DESTDIR)/etc/jt/rainbow.conf ]; then printf '%s\n' 'rainbow=off' > $(DESTDIR)/etc/jt/rainbow.conf; fi; \
	chmod 0666 $(DESTDIR)/etc/jt/rainbow.conf 2>/dev/null || true; \
	echo "installed accent config $(DESTDIR)/etc/jt/accent.conf"; \
	echo "installed rainbow config $(DESTDIR)/etc/jt/rainbow.conf"
	@# Install a distro-appropriate PAM config when possible for portability.
	@pamtmp=$$(mktemp $${TMPDIR:-/tmp}/jtgreeter.pam.XXXXXX) || exit 1; \
	trap 'rm -f "$$pamtmp"' 0 1 2 3 15; \
	pam_installed=0; \
	if [ -f "$(PAMDIR)/system-local-login" ]; then \
		printf '%s\n' '#%PAM-1.0' 'auth       include      system-local-login' 'account    include      system-local-login' 'password   include      system-local-login' 'session    include      system-local-login' > "$$pamtmp"; \
		install -Dm644 "$$pamtmp" $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; pam_installed=1; \
		echo "installed PAM config (system-local-login) to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter"; \
	elif [ -f "$(PAMDIR)/system-login" ]; then \
		printf '%s\n' '#%PAM-1.0' 'auth       include      system-login' 'account    include      system-login' 'password   include      system-login' 'session    include      system-login' > "$$pamtmp"; \
		install -Dm644 "$$pamtmp" $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; pam_installed=1; \
		echo "installed PAM config (system-login) to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter"; \
	elif [ -f "$(PAMDIR)/login" ]; then \
		printf '%s\n' '#%PAM-1.0' 'auth       include      login' 'account    include      login' 'password   include      login' 'session    include      login' > "$$pamtmp"; \
		install -Dm644 "$$pamtmp" $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; pam_installed=1; \
		echo "installed PAM config (login) to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter"; \
	elif [ -f "$(PAMDIR)/common-auth" ]; then \
		printf '%s\n' '#%PAM-1.0' '@include common-auth' '@include common-account' '@include common-password' '@include common-session' > "$$pamtmp"; \
		install -Dm644 "$$pamtmp" $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; pam_installed=1; \
		echo "installed PAM config (common-*) to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter"; \
	elif [ -f "$(PAMDIR)/system-auth" ]; then \
		printf '%s\n' '#%PAM-1.0' 'auth       include      system-auth' 'account    include      system-auth' 'password   include      system-auth' 'session    include      system-auth' > "$$pamtmp"; \
		install -Dm644 "$$pamtmp" $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; pam_installed=1; \
		echo "installed PAM config (system-auth) to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter"; \
	fi; \
	if [ "$$pam_installed" -eq 0 ]; then \
		install -Dm644 jtgreeter.pam $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter; \
		echo "installed default PAM config to $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter (verify for your distro)"; \
	fi
	@init="$(INIT)"; \
	if [ "$$init" = "auto" ]; then \
		if [ -d /run/systemd/system ] || command -v systemctl >/dev/null 2>&1; then \
			init=systemd; \
		elif [ -d /run/openrc ] || [ -x /sbin/openrc-run ] || command -v rc-service >/dev/null 2>&1; then \
			init=openrc; \
		else \
			init=none; \
		fi; \
	fi; \
	case "$$init" in \
		systemd) \
			unittmp=$$(mktemp $${TMPDIR:-/tmp}/jtgreeter.service.XXXXXX) || exit 1; \
			trap 'rm -f "$$unittmp"' 0 1 2 3 15; \
			sed 's|@BINDIR@|$(BINDIR)|g' jtgreeter.service > "$$unittmp"; \
			install -Dm644 "$$unittmp" $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/jtgreeter.service; \
			echo "installed systemd service to $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/jtgreeter.service"; \
			install -Dm644 seatd-jtgreeter.conf $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/seatd.service.d/jtgreeter.conf; \
			echo "installed seatd drop-in to $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/seatd.service.d/jtgreeter.conf (writable /run for seatd's socket on systemd >= 263)"; \
			;; \
		openrc) \
			inittmp=$$(mktemp $${TMPDIR:-/tmp}/jtgreeter.initd.XXXXXX) || exit 1; \
			trap 'rm -f "$$inittmp"' 0 1 2 3 15; \
			sed 's|@BINDIR@|$(BINDIR)|g' jtgreeter.initd > "$$inittmp"; \
			install -Dm755 "$$inittmp" $(DESTDIR)$(OPENRC_INITDIR)/jtgreeter; \
			echo "installed OpenRC init script to $(DESTDIR)$(OPENRC_INITDIR)/jtgreeter"; \
			if [ -z "$(DESTDIR)" ]; then \
				echo "to enable: rc-update add jtgreeter default"; \
			fi; \
			;; \
		none) \
			echo "no systemd/openrc init detected; skipping startup entry (set INIT=systemd or INIT=openrc to force)"; \
			;; \
		*) \
			echo "unknown INIT='$$init' (expected auto|systemd|openrc|none)" >&2; exit 1; \
			;; \
	esac

# Opt-in inittab edit. Run `make install greeter` to disable the tty1 getty
# after installing; plain `make install` never touches /etc/inittab.
greeter:
	@init="$(INIT)"; \
	if [ "$$init" = "auto" ]; then \
		if [ -d /run/systemd/system ] || command -v systemctl >/dev/null 2>&1; then \
			init=systemd; \
		elif [ -d /run/openrc ] || [ -x /sbin/openrc-run ] || command -v rc-service >/dev/null 2>&1; then \
			init=openrc; \
		else \
			init=none; \
		fi; \
	fi; \
	if [ "$$init" != "openrc" ]; then \
		echo "skipping /etc/inittab edit: init is '$$init' (expected openrc; set INIT=openrc to force)"; \
		exit 0; \
	fi; \
	if [ -n "$(DESTDIR)" ]; then \
		echo "skipping /etc/inittab edit: DESTDIR is set"; \
		exit 0; \
	fi; \
	if [ ! -f /etc/inittab ]; then \
		echo "skipping /etc/inittab edit: /etc/inittab not found"; \
		exit 0; \
	fi; \
	if grep -q '^# jtgreeter-disabled: ' /etc/inittab 2>/dev/null; then \
		echo "tty1 getty/agetty entries already disabled in /etc/inittab"; \
		exit 0; \
	fi; \
	if grep -Eq '^[[:space:]]*[^#].*tty1' /etc/inittab 2>/dev/null && \
	   grep -Eq '^[[:space:]]*[^#].*(getty|agetty)' /etc/inittab 2>/dev/null; then \
		cp -f /etc/inittab /etc/inittab.bak.jtgreeter 2>/dev/null || true; \
		sed -i '/^[[:space:]]*#/b; /tty1/{ /getty/b c; /agetty/b c; b }; b; :c s/^/# jtgreeter-disabled: /' /etc/inittab || true; \
		if grep -q '^# jtgreeter-disabled: ' /etc/inittab 2>/dev/null; then \
			echo "commented out active tty1 getty/agetty entries in /etc/inittab (backup: /etc/inittab.bak.jtgreeter)"; \
			command -v init >/dev/null 2>&1 && init q >/dev/null 2>&1 || true; \
			command -v telinit >/dev/null 2>&1 && telinit q >/dev/null 2>&1 || true; \
		fi; \
	else \
		echo "no active tty1 getty/agetty entries found in /etc/inittab; nothing to disable"; \
	fi

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/jtgreeter
	rm -f $(DESTDIR)$(BINDIR)/jtgreeterctl
	rm -f $(DESTDIR)$(SYSCONFDIR)/pam.d/jtgreeter
	rm -f $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/jtgreeter.service
	rm -f $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/seatd.service.d/jtgreeter.conf
	rmdir $(DESTDIR)$(SYSTEMD_SYSTEM_UNITDIR)/seatd.service.d 2>/dev/null || true
	rm -f $(DESTDIR)$(OPENRC_INITDIR)/jtgreeter
	rm -f $(DESTDIR)/etc/jt/accent.conf
	rm -f $(DESTDIR)/etc/jt/rainbow.conf
	rmdir $(DESTDIR)/etc/jt 2>/dev/null || true
	@if [ -z "$(DESTDIR)" ] && [ -f /etc/inittab ] && grep -q '^# jtgreeter-disabled: ' /etc/inittab 2>/dev/null; then \
		if sed -i 's/^# jtgreeter-disabled: //' /etc/inittab; then \
			rm -f /etc/inittab.bak.jtgreeter; \
			echo "restored tty1 getty/agetty entries in /etc/inittab"; \
			command -v init >/dev/null 2>&1 && init q >/dev/null 2>&1 || true; \
			command -v telinit >/dev/null 2>&1 && telinit q >/dev/null 2>&1 || true; \
		fi; \
	fi

clean:
	rm -rf build jtgreeter jtgreeterctl

distclean: clean

.PHONY: all install greeter uninstall clean distclean
