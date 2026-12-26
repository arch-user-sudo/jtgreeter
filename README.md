# jtgreeter

JTLab Greeter is a Wayland login screen that also works as a lockscreen.

## Accent and rainbow mode

`jtgreeterctl accent '#RRGGBB'` (or `jtgreeterctl '#RRGGBB'`) sets the accent
used by both the greeter and the `--lock` screen. Rainbow mode is a shared
setting in `/etc/jt/rainbow.conf`, which `jtsettings` owns and which the greeter
only reads. The only valid values are:

```text
rainbow=on
rainbow=off
```

`jtgreeterctl rainbow` prints the current value but never writes it. The files
are read at startup and polled while running. For a single launch,
`jtgreeter rainbow` (or `--rainbow`) also enables the cycle.

## Session selection

The greeter discovers Wayland sessions from
`/usr/local/share/wayland-sessions` and `/usr/share/wayland-sessions`.
Press **Ctrl+Tab** to open the session menu and cycle through the available
sessions; use **Up/Down** or **Ctrl+Tab** to change the selection, **Enter** to
confirm, and **Esc** to close the menu. The chosen session is shown below the
sign-in button and is remembered in `/var/lib/jtgreeter/session`.

## Install

```sh
make
sudo make install
```

Plain `make install` installs the binaries, PAM config, and the service file for
your detected init system. It does **not** modify `/etc/inittab`.

## Enabling at boot

### OpenRC

OpenRC is supported: run the install command with the extra `greeter` target,
then switch over your login manager immediately:

```sh
sudo make install greeter
sudo rc-service <your-current-login-manager> stop
sudo rc-update del <your-current-login-manager> default
sudo rc-update add jtgreeter default
```

`make install greeter` comments out the active `tty1` getty/agetty entries in
`/etc/inittab` (saving a backup at `/etc/inittab.bak.jtgreeter`) and reloads
init right away. **Do not reboot or log out before disabling your old login
manager and enabling `jtgreeter`**, or you may be left without a login prompt
on `tty1`.

`make uninstall` restores the original `/etc/inittab` entries and removes the
backup.

### systemd

The installer places `jtgreeter.service` but does not enable it and does not
disable any display manager you are currently using. To switch over manually:

```sh
sudo systemctl disable --now <your-current-display-manager>
sudo systemctl enable --now jtgreeter.service
```

`jtgreeter` manages PAM/logind sessions itself, so the service must not set
`PAMName`/utmp (the shipped unit already avoids this). Reboot is not required,
but make sure your old display manager is disabled before enabling `jtgreeter`.

On systemd the greeter gets its seat (DRM/input) from `seatd` via libseat —
it has no logind session of its own, so the logind backend cannot work. The
unit therefore wants `seatd.service`, and the installer also puts a drop-in
at `seatd.service.d/jtgreeter.conf` (`ReadWritePaths=/run`). That drop-in is
required on systemd ≥ 263: `/run` became read-only under
`ProtectSystem=strict` (which seatd's shipped unit uses), so seatd failed
with `Could not bind socket: Read-only file system`, `/run/seatd.sock` was
never created, and `jtgreeter` crash-looped with "failed to create backend".
If you installed before this drop-in existed, apply it manually:

```sh
sudo install -Dm644 seatd-jtgreeter.conf /usr/lib/systemd/system/seatd.service.d/jtgreeter.conf
sudo systemctl daemon-reload
sudo systemctl reset-failed seatd.service jtgreeter.service
sudo systemctl restart seatd.service jtgreeter.service
```
