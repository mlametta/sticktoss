# The sticktoss server (online play, experimental)

A small program that brings two players together for the game's own online head-to-head match. **One person runs it;
players only type its address into the game** and never touch their routers.

It does three things:
- gives every player a code, so a friend can find them;
- answers the questions the game used to ask EA's servers;
- passes the match packets on when two players can't reach each other directly.

It needs almost nothing: one CPU core, 256 MB of memory, 2 GB of disk. A match sends about 13 kbit/s per player.
It is one Python file without any extra packages. No game files, no accounts, nothing is stored.

## On Proxmox, step by step

1. **Make a container** (Create CT): template Debian 12 or newer, *Unprivileged* ticked, *Nesting* ticked (both are the
   defaults; without nesting the service can't start), 1 core, 256 MB memory, 2 GB disk. Give it a **fixed address** in your
   network, for example `192.168.1.50/24`.
2. **Copy this folder into it**, for example to `/root/netplay-server`, and in the container's console run:
   ```sh
   cd /root/netplay-server
   sh install.sh
   ```
   It installs the server as a service that starts by itself, makes up a server password and prints it.
3. **Open one port on your router**: forward port **42130, TCP and UDP**, to the container's address. Nothing else.
   Don't forward it to the Proxmox host itself.
4. **Give your friends** your internet address (or a domain name that points to it) and the server password.

Try it: in the game press F1, open *Online play*, type the address and password, *Go online*.

If a player in the same house as the server can't connect with the internet address, their router can't loop back;
let that player type the container's own address instead.

## Settings and care

| What | How |
|---|---|
| Password, port | `/etc/sticktoss-server.env`, then `systemctl restart sticktoss-server`. Password: up to 63 plain letters, digits and dashes, no spaces or quotes |
| Another port | change it there and on the router; players type `address:port` |
| Is it running? | `systemctl status sticktoss-server` |
| What happened? | `journalctl -u sticktoss-server -e` |
| Update | copy the new files over and run `sh install.sh` again; password and port stay |
| Remove | `systemctl disable --now sticktoss-server`, delete `/opt/sticktoss-server`, `/etc/sticktoss-server.env` and `/etc/systemd/system/sticktoss-server.service` |

Without systemd: `STICKTOSS_PASSWORD=... python3 sticktoss_server.py --port 42130`.

## Safety

- Only players with the server password get past the first line; ten wrong tries lock an address out for ten minutes.
- The service runs as a user of its own that can write nothing and see no home folders.
- Addresses are never written to the log. Player names are.
- What passes through is not encrypted: names, room codes, controller input. The password itself is never sent, but don't
  reuse one from somewhere else.
- When both players allow a direct link, their games learn each other's internet address. In the game this can be
  switched off per player.
- The game was written in 2015 for a closed network and trusts what the other player's game sends. **Play with people you
  know** and don't publish the password.
