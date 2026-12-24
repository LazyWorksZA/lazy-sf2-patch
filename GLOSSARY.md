# Lazy SF2 Patch

The mod's own vocabulary: its files, settings and features as players and developers see them. Game-engine terms live in the private `lazy-sf2-recon` knowledge base.

## Language

**Netcode DLL**:
The mod's multiplayer file, `Core\LazySF2PatchNet.dll`, which the game itself loads when the player opens multiplayer. It holds the lobby, sessions, the protocol and world sync.
_Avoid_: network layer, NET DLL, net plugin

**Co-op campaign**:
One of the game's own campaigns, owned and saved by the host, whose missions other pilots join on the host's side. The group may change from mission to mission.
_Avoid_: multiplayer campaign, shared campaign, dynamic campaign

**Main flight**:
The flight of a co-op campaign mission that the mission's success is judged by, and whose outcome feeds back into the campaign. Any pilot may fly in it, and the host doesn't have to.
_Avoid_: host's flight, player flight
