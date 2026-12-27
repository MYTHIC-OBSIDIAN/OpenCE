/*
HALO_PORT_LIMITS.H

Multiplayer session limits of the native builds (Windows, Linux),
force-included by halo_linux_prefix.h and halo_windows_prefix.h.

The Xbox game allows 16 players on at most 4 machines (up to 4 players each
on split screen). The native builds allow 128 players on up to 128
machines; split screen stays at 4 players per machine.

128 is the largest session that fits the game's existing records: player,
machine and team indices are stored in signed chars (0..127 with NONE), and
a finishing place in 7 bits.
*/

#ifndef __HALO_PORT_LIMITS_H
#define __HALO_PORT_LIMITS_H

/* ---------- session limits */

#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS 128
/* ... and of a campaign co-op game: two, as the Xbox's split screen co-op
(network_server_manager.c holds a co-op game's most players to it) */
#define HALO_PORT_COOPERATIVE_MAXIMUM_PLAYERS 2
#define HALO_PORT_MAXIMUM_NETWORK_MACHINES 128

/* a host polls its listening socket and one socket per machine; the Xbox's
Winsock headers default to 64 (the prefix headers define FD_SETSIZE from
this before any of them is read) */
#define HALO_PORT_FD_SETSIZE 256

/* ---------- memory capacity for these limits (game state and pools) */

#include "halo_port_capacity.h"

/* ---------- struct network_game layout

The game settings record (struct network_game) is declared separately in
several networking and interface units; its layout follows from the limits.
Every copy checks its offsets against these values. The Xbox values (4
machines, 16 players) are 0x226 and 0x434. */

#define HALO_PORT_NETWORK_MACHINE_SIZE 0x44
#define HALO_PORT_NETWORK_PLAYER_SIZE 0x20
#define HALO_PORT_NETWORK_GAME_MACHINES_OFFSET 0x114
#define HALO_PORT_NETWORK_GAME_PLAYER_COUNT_OFFSET \
	(HALO_PORT_NETWORK_GAME_MACHINES_OFFSET + HALO_PORT_MAXIMUM_NETWORK_MACHINES * HALO_PORT_NETWORK_MACHINE_SIZE)
#define HALO_PORT_NETWORK_GAME_PLAYERS_OFFSET (HALO_PORT_NETWORK_GAME_PLAYER_COUNT_OFFSET + 2)
#define HALO_PORT_NETWORK_GAME_PLAYERS_END \
	(HALO_PORT_NETWORK_GAME_PLAYERS_OFFSET + HALO_PORT_MAXIMUM_NETWORK_PLAYERS * HALO_PORT_NETWORK_PLAYER_SIZE)
#define HALO_PORT_NETWORK_GAME_RANDOM_SEED_OFFSET (HALO_PORT_NETWORK_GAME_PLAYERS_END + 2)
/* (then the gametype's PC options, struct game_variant_options: 0x2C bytes) */
#define HALO_PORT_NETWORK_GAME_VARIANT_OPTIONS_OFFSET (HALO_PORT_NETWORK_GAME_PLAYERS_END + 0xA)
#define HALO_PORT_NETWORK_GAME_LOCAL_DATA_OFFSET (HALO_PORT_NETWORK_GAME_PLAYERS_END + 0x36)
#define HALO_PORT_NETWORK_GAME_SIZE (HALO_PORT_NETWORK_GAME_PLAYERS_END + 0x3A + 64) /* MCC content and metadata SHA-256 */

/* ---------- system link protocol

The native builds' messages differ from the Xbox game's (longer arrays, the
game settings record in fragments), so they search for games with their own
protocol version and never see the Xbox game's, or it theirs. */

#define HALO_PORT_NETWORK_GAME_MESSAGE_VERSION 2

/* The native builds' network code has a version of its own (an unsigned
16-bit number): machines of different versions cannot play together, and a
client does not join a host of another version, but tells the player which
is newer (network_client_manager.c). A host advertises it, with its netcode,
in its game's advertisement's reserved bytes (network_server_message_handler.c),
which hosts built before there was a version send as zeros: version 0.
Raise it with any change to what the machines send each other. */
/* This fork's own numbers (LAN-only: never the same as OpenCE's, whose
machines it does not meet). Version 49 takes OpenCE's 42 and 43: MCC map
admission and sharing (the game record's MCC content and metadata digests),
shared checkpoint, boat, clock and scripted-pose agreement, an MCC map's
damage impulses along the damage's direction, a vehicle on its side
throwing its riders, chat marking the host's lines, a co-op cutscene's sound
carrying how far the host has played it, an MCC conversion's allowance at a
round's start, and players riding the vehicles they stand on. Version 50:
network co-op again (Create Game's campaign maps), at most two players.
Version 51: a player's unit state says it has begun getting out of its seat
(_distributed_unit_exiting_seat_bit), which a client then plays as the host
does, not once it is out; and a co-op object look says, above a vehicle's
hatches, that the host's scripts fly it (UNIT_LOOK_POWERED), so a client's
copy powers its seats as the host's does.
Version 52: the host resends the animations scripts play on scenery every
refresh (_coop_event_scenery_animation_resync), and an object look says a
unit no player's is held still (UNIT_LOOK_SUSPENDED).
Version 53: an object look carries a cutscene character's vehicle seat,
face (emotion), stance, blinking, aim and base animation (UNIT_LOOK_CHARACTER
and the look's character fields).
Version 54: the look of a vehicle the host's scripts fly carries its
function inputs (function_values), which a recording's controls drive.
Version 55: the scripts' reflection tint reaches clients
(_coop_event_reflection_tint), and a client's RESTART LEVEL asks the host
(_coop_pause_request_restart).
Version 56: for a few seconds after the host reverts (a skipped cutscene, a
revert to a checkpoint) its co-op events and inventories go on the reliable
stream, behind the checkpoint and the objects' snapshot, and a client applies
an event that came so though a datagram's later one overtook it.
Version 57: the host sends which named objects there are at once when that
changes, and the tick after, besides every half second.
Version 58: the host sends a client's player's achievements to it
(_coop_event_achievement, on the reliable stream).
Version 59: OpenCE 1.0.7's fixes, which machines must agree on: riders of a
client's vehicle (vehicle riding), co-op script BSP switches and the
stranded players they move, latched buttons through an input stall, and
square roots in single precision.
Version 60: OpenCE 1.0.8's map sharing: zlib-compressed Custom Edition map
pieces and MCC package blocks (asked for only of a machine that says it can
send them), and a download asking eight pieces of each machine at once.
Version 61: OpenCE's boost fixes: the host marks its push of a vehicle by the
vehicle's own looping effect (a boost) on the damage aftermath event
(_damage_event_vehicle_push_bit), which its driver's machine gave it already,
and takes such a vehicle as fast as that push takes it. */
#define HALO_PORT_NETWORK_VERSION 61
/* ... the advertisement's reserved bytes: the version (a little-endian word),
then flags (the byte after them, once OpenCE's gametypes' kind, zero) */
#define HALO_PORT_ADVERTISED_VERSION_OFFSET 0
#define HALO_PORT_ADVERTISED_FLAGS_OFFSET 2
/* ... the host plays the distributed netcode (always, since the lockstep
netcode was removed; hosts of version 4 built before then may not) */
#define HALO_PORT_ADVERTISED_DISTRIBUTED_FLAG 0x01
/* ... the game is under way (loading, playing or over), not in its lobby:
the menus show it before joining it (hosts built before then never set it) */
#define HALO_PORT_ADVERTISED_IN_PROGRESS_FLAG 0x02
/* ... the host is a dedicated server, with no player of its own (halo
--server: port/linux/src/server_mode.c): the menus say so (from version 39) */
#define HALO_PORT_ADVERTISED_DEDICATED_FLAG 0x04

/* a message header's 12-bit length allows messages of up to 0xFFF bytes,
header included; the per-tick update of 128 players is 3,857 */
#define HALO_PORT_MAXIMUM_NETWORK_MESSAGE_SIZE 0x1000

/* the packet codec's limit on a decoded or encoded packet; the per-tick
update of 128 players decodes to 0x1010 bytes */
#define HALO_PORT_NETWORK_PACKET_SIZE 0x1100

/* the game settings record (HALO_PORT_NETWORK_GAME_SIZE, 13,200 bytes at 128
machines and players) does not fit one message; it is sent in pieces of
this many bytes (4 pieces), each 3,594 bytes on the wire */
#define HALO_PORT_NETWORK_GAME_SETTINGS_FRAGMENT_SIZE 0xE00

#endif /* __HALO_PORT_LIMITS_H */
