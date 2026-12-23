# Local multiplayer

## On one PC

Choose Free Play, pick the event and set the number of players in the game. Connect a controller for each
player and press a button on each in player order. Keyboard and controller assignments are described in
[Controllers](controllers.md). You can play on one screen without opening a network room.

## Between PCs

Use the same game update and runtime build on both PCs. Connect them to the same trusted home network.
Wi-Fi and Ethernet can work together if the router lets the devices reach each other.

1. Choose the same mode on both machines. For **Local Play** use the wireless tile on the main menu.
   For **LAN Play** hold L and R together and click the left stick on that menu. The tile changes to LAN Play.
   Repeat the shortcut to switch back.
2. Choose one or two players on each PC. On the host, choose **Create a room**.
3. On the other PC, refresh if necessary. The host's room is listed with its name: choose it and confirm.
4. Once both names appear, the host presses + or − to continue. Choose the rules, characters and court.

Local Play uses a PC room protocol over the LAN. Use a trusted network because room information and names
are visible to nearby PCs. This implementation has no Nintendo account connection, online matchmaking,
console wireless interoperability or GameShare streaming. The two room lists are separate.

A match between PCs runs at 60 steps a second, whatever **Game frame rate cap** says: the game's own rule for both to stay
together. Frame generation still makes the picture smoother, and each PC can use its own graphics settings.

## If the room is missing

Check that the PCs are on the same subnet, guest network isolation is off and the game is allowed on the
private network. Local Play uses UDP port 11452 for rooms. The game also opens its own sockets.
No port forwarding is needed.

The default interface is the one your PC uses for the internet. With several adapters, pass `--lan-ip 192.168.1.20` on the PC that owns
that address. To direct discovery to a particular neighbor, add `--lan-peer 192.168.1.21` on that PC and
reverse the addresses on the other. Substitute the actual addresses. The environment variables are
`MTF_LAN_IP` and `MTF_LAN_PEER`. Both default to `auto`. Set `--lan-ip off` to disable room setup.
