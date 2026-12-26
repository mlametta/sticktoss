# The sticktoss server (online play, experimental)

A small program that brings two players together for the game's own online head-to-head match. **One person runs it;
players only type its address into the game** and never touch their routers.

It does three things:
- gives every player a code, so a friend can find them;
- answers the questions the game used to ask EA's servers;
- passes the match packets on when two players can't reach each other directly.

It needs almost nothing: one CPU core, 256 MB of memory, 2 GB of disk. A match sends about 13 kbit/s per player.
It is one Python file without any extra packages. No game files, no accounts, nothing is stored.

Pick **one** of two ways to run it: in a Proxmox container of its own, or with Docker on a Linux machine that already has it.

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
3. Go on with *Open the port* below.

## With Docker, step by step

For a **Linux** machine with Docker and its compose plugin (`docker compose version` must answer). On Proxmox that is best a
small virtual machine; Proxmox advises against Docker inside its containers. Docker Desktop on Windows or Mac is not
suitable: it can hide the players' real addresses from the server.

1. **Copy this folder** onto that machine and open a console in it.
2. **Make up a password**, once. This writes one into the file `.env` and shows it:
   ```sh
   echo "STICKTOSS_PASSWORD=$(tr -dc a-z0-9 </dev/urandom | head -c 14)" > .env
   chmod 600 .env
   cat .env
   ```
3. **Build and start it:**
   ```sh
   docker compose up -d --build
   docker compose logs
   ```
   The log must say `ready on port 42130 (TCP and UDP), password needed`. From now on it starts by itself with Docker.
4. Go on with *Open the port* below.

This Docker setup is new and has not been tried yet; please report what does not work.

The container uses the machine's own network, so there are no ports to map. If the machine has a firewall, allow
42130 TCP and UDP in it.

## Open the port and tell your friends

1. **Open one port on your router**: forward port **42130, TCP and UDP**, to the fixed address of the container (Proxmox) or
   of the machine that runs Docker. Nothing else, and never to the Proxmox host itself.
2. **Give your friends** your internet address (or a domain name that points to it) and the server password.

Try it: in the game press F1, open *Online play*, type the address and password, *Go online*.

If a player in the same house as the server can't connect with the internet address, their router can't loop back;
let that player type the server's address inside your network instead.

## Settings and care

| What | Proxmox container | Docker (in this folder) |
|---|---|---|
| Password, port | `/etc/sticktoss-server.env`, then `systemctl restart sticktoss-server` | `.env` (`STICKTOSS_PASSWORD=`, `STICKTOSS_PORT=`), then `docker compose up -d` |
| Is it running? | `systemctl status sticktoss-server` | `docker compose ps` |
| What happened? | `journalctl -u sticktoss-server -e` | `docker compose logs` |
| Update | copy the new files over and run `sh install.sh` again; password and port stay | copy the new files over, keep `.env`, then `docker compose up -d --build` |
| Remove | `systemctl disable --now sticktoss-server`, delete `/opt/sticktoss-server`, `/etc/sticktoss-server.env` and `/etc/systemd/system/sticktoss-server.service` | `docker compose down --rmi all`, then delete this folder |

Password: up to 63 plain letters, digits and dashes, no spaces or quotes. For another port, change it there and on the
router; players then type `address:port`.

With neither: `STICKTOSS_PASSWORD=... python3 sticktoss_server.py --port 42130`.

## Safety

- Only players with the server password get past the first line; ten wrong tries lock an address out for ten minutes.
- At most 100 connections may wait to sign in; when more come, the oldest are dropped. That keeps a simple flood from
  locking your friends out. Nothing here can stop somebody from filling your whole internet line.
- The service runs as a user of its own that can write nothing and see no home folders. The Docker container is just as
  closed: no rights, nothing writable, 128 MB of memory at most.
- Addresses are never written to the log. Player names are.
- What passes through is not encrypted: names, room codes, controller input. The password itself is never sent, but don't
  reuse one from somewhere else.
- When both players allow a direct link, their games learn each other's internet address. In the game this can be
  switched off per player.
- The game was written in 2015 for a closed network and trusts what the other player's game sends. **Play with people you
  know** and don't publish the password.
