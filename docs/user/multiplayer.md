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
console wireless interoperability or GameShare streaming: picking an online mode or GameShare shows a message that says
so and goes back (GameShare asks its own questions first). The two room lists are separate.

Both PCs need the same version of MTF Recomp. Local Play checks it and tells both players when the versions differ. LAN
Play does not check, and neither compares mods: use the same ones.

A match between PCs runs at 60 steps a second, whatever **Game frame rate cap** says: the game's own rule for both to stay
together. Frame generation still makes the picture smoother, and each PC can use its own graphics settings.

With the [performance monitor](settings.md) on (F10), a match between PCs has a row with the ping and how many of the last
64 steps waited for the other PC. The ping is the game's own and counts a few frames of its work: about 50 ms
even on one PC, so it reads higher than the network's. Waits mean the network is slow; a low frame rate without waits is the PC.

## Over the internet, with a VPN

A mesh VPN puts PCs in different homes on one private network. The game then finds the other PC as if it were at home;
it still reaches nothing else on the internet. **This has not been tried yet between two real PCs**: the code was
checked, not a match.

Every player needs their own copy of the game and the same version of MTF Recomp.

**Tailscale**

1. Install [Tailscale](https://tailscale.com) on both PCs. Put both in one network, or have one player share their PC with
   the other. Turn "exit node" off.
2. Note the address of each PC in Tailscale (100.x.y.z).
3. On each PC start the game with both addresses, its own first:
   `mtf-recomp --lan-ip 100.64.0.1 --lan-peer 100.64.0.2`, and the other way round on the other PC.
4. Play as [between PCs](#between-pcs).

**ZeroTier**

1. Install [ZeroTier](https://www.zerotier.com) on both PCs, join the same network and authorise both in its panel.
2. Start the game on each PC with that PC's ZeroTier address: `mtf-recomp --lan-ip 10.147.17.5`. If the room does not
   show, add `--lan-peer` with the other's address.

What to expect:

- The game waits for everybody's buttons at each step. Each millisecond of ping is felt in your shots, and a lost packet
  freezes the match for a moment. A network ping (what `ping`
  shows) up to about 60 ms should play well and above 100 to 120 ms badly; these are estimates.
- Above about 180 ms the room is not found at all.
- A VPN that cannot connect the PCs directly sends everything through a server of its own, which is much slower.
  `tailscale ping <address>` says whether the way is direct.
- Let only people you trust into the VPN: whoever is in it can reach your PC as if at your home.
- Windows often marks a VPN as a public network. The rule the setup program makes is for private ones: set the VPN's
  network to private in Windows' network settings, or allow the game yourself.

## If the room is missing

Check that the PCs are on the same subnet, guest network isolation is off and the game is allowed on the
private network. Local Play uses UDP port 11452 for rooms. The game also opens its own sockets.
No port forwarding is needed.

If Windows Firewall is in the way, run the [setup program](installing.md) again and tick the box about the private
network. If you once answered "Cancel" when Windows asked about the game, it made a rule that blocks it, and that one
wins: delete it among the inbound rules of Windows Defender Firewall.

The default interface is the one your PC uses for the internet. With several adapters, pass `--lan-ip 192.168.1.20` on the PC that owns
that address. To direct discovery to a particular neighbor, add `--lan-peer 192.168.1.21` on that PC and
reverse the addresses on the other. Substitute the actual addresses. The environment variables are
`MTF_LAN_IP` and `MTF_LAN_PEER`. Both default to `auto`. Set `--lan-ip off` to disable room setup.
