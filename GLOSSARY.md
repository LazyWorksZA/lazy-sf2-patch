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

**PvP**:
The umbrella word for flying with pilots as each other's opponents: a **dogfight** or an **opposed mission**. A single session or mission is always called by one of those two names.
_Avoid_: versus, engagement (any fight, also one with the AI)

**Dogfight**:
A **PvP** free-for-all with pilots only: everyone starts in the air, fights everyone else, and respawns after being shot down.
_Avoid_: deathmatch, arena, dogfight mission

**Opposed mission**:
A **PvP** single mission, with its AI aircraft and targets, in which pilots take seats in flights on both sides.
_Avoid_: PvP mission, adversarial mission, red versus blue

**Blue side** and **Red side**:
The two sides of an **opposed mission**, named the same for every pilot: Blue is the side the mission was made for, Red is its opponent.
_Avoid_: friendly side, enemy side (each pilot's own side is friendly to them)

**Pilot colour**:
The colour a pilot picks to be known by: opponents see it when they target that pilot, and everyone sees it in the pilot list and on messages about them.
_Avoid_: player colour, team colour

**Manual install**:
Putting the mod's files in the game folder from the zip, without the installer.
_Avoid_: portable version
