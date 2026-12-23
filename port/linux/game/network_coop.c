/*
NETWORK_COOP.C

Campaign co-op over the network (port/linux/NETCODE.md).

A network game on a campaign map, with no game engine running, is co-op.
Only the host runs the map's scripts (game.c), so everything the scripts do
that clients need to see is sent from this file:

- Presentation, every tick: whether a cinematic is playing, the letterbox,
  the camera, the screen fade, the HUD settings the scripts control (what
  is shown, the mission timer), the players' maximum vitality, and
  whether the cutscene can be skipped. A client plays them one a tick by the host's clock, a
  couple of ticks behind the newest, so the camera keeps an even pace. It
  starts and stops its own cinematic to match, and while the host's scripts
  hold the camera draws the host's view (a shot, or the eyes of the unit the
  scripts' first-person camera is on, that unit not drawn), as split screen
  co-op shows every player the scripts' camera; otherwise its own. If the
  host goes quiet for two seconds, the client ends the cinematic so its
  players aren't stuck.
- Events, which happen once: script sounds (dialogue, music, ambience),
  chapter titles, help and objective text, "Checkpoint" messages, screen
  shake, nav points, and custom animations on units and scenery. Each is
  sent in three ticks' messages in case one is lost, and numbered so a
  client applies each exactly once, in order, on the tick the presentation
  of the host tick that sent it plays: a cutscene's lines and animations
  start with its camera and fades, as on the host. The engine calls the
  network_coop_note_ functions (network_coop.h) to queue them.
- Devices (doors, elevators, switches, lights). A device moves toward its
  device group's value (devices.c). On a client nothing sets those values
  but this file: doors a player walks up to and switches a player uses are
  decided by the host (the player's action is relayed to it). The host
  sends a group's value for three ticks when it changes, plus a few groups
  every tick in rotation, those that have moved since the map loaded more
  often. A scenario group is identified by its index, which is the same on
  every machine; a device's own group by the device.
- Breakable surfaces (glass) the host breaks, each once as it breaks and
  a few at a time again in rotation (for a late joiner or a lost message).
- Named objects (scenery and devices) the scripts create or destroy.
  network_objects.c already handles units, vehicles, weapons and equipment.
  Twice a second the host sends which object names currently exist. A
  client that sees the same difference twice in a row, on the same BSP,
  creates or deletes its copy.
- State a late joiner would otherwise lack, resent every two seconds and on
  the tick a machine joins (host_resend): where scripted scenery and
  machines have moved, how objects look (permutations, scale), what the
  scripts have attached, the looping sounds playing, the full-screen
  cinematic effect and the nav points; on a join also the objective, the
  object names and every device that has moved.
- The view of a client with nobody to spectate yet: the host's view from
  behind, eased so it doesn't jerk.

The host also makes up for scripts written for one player: vitality they
set on player0 is set on every player (a10's shields), and a Pelican's
Warthog drop brings more Warthogs in a larger game.

Friendly fire between two players is also each player's own choice
(network.coop_own_friendly_fire): both must play with it. A client's input
says its choice, and the host, which alone deals damage, keeps everyone's.
A player away from the controls for over 70 seconds is hurt by every
player, whatever either chose, until their next input.

Either player skips a cutscene, as in split screen co-op: the host's skip
key during a skippable cutscene skips it, and a client's asks the host to
(a pause request: there is no vote). The skip itself is the campaign's: the host reverts to the state saved when the cutscene began
and the script carries on past it. Clients catch up through the object,
device and name syncs. The host keeps its clock running through the revert,
because the netcode needs it to only go forward (network_coop_reverted).
A failed mission (game_lost, or the scripts' game_revert) reverts the same
way, rather than leaving the players stuck in the failure's cutscene.

Objects (scenery and devices) that aren't synced by network_objects.c are
found on a client by their scenario name, or, unnamed, by their object
index and tag, since the map placed them at the same index everywhere.
*/

/* ---------- headers */

#include "cseries.h"
#include "mcc_object_names.h"
#include "cseries/errors.h"
#include "cache/cache_files.h"
#include "camera/camera_scripting.h"
#include "camera/director.h"
#include "camera/observer.h"
#include "cutscene/cinematics.h"
#include "devices/devices.h"
#include "effects/effect_definitions.h"
#include "effects/player_effects.h"
#include "game/game.h"
#include "game/game_allegiance.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "game/player_queues_new.h"
#include "hs/hs.h"
#include "hs/hs_library_external.h"
#include "interface/hud.h"
#include "interface/hud_definitions.h"
#include "interface/hud_messaging.h"
#include "interface/hud_unit.h"
#include "interface/hud_weapon.h"
#include "items/items.h"
#include "objects/object_lights.h"
#include "objects/object_lights_rendering.h"
#include "render/render.h"
#include "rasterizer/rasterizer.h"
#include "main/main.h"
#include "models/model_animation_definitions.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "networking/network_game_globals.h"
#include "networking/network_game_manager.h"
#include "objects/object_definitions.h"
#include "objects/objects.h"
#include "objects/object_types.h"
#include "objects/damage.h"
#include "objects/scenery.h"
#include "physics/breakable_surfaces.h"
#include "structures/structure_bsp_definitions.h"
#include "physics/collisions.h"
#include "rasterizer/rasterizer_cinematics.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "sound/game_sound.h"
#include "sound/sound_manager.h"
#include "sound/sound_definitions.h"
#include "units/bipeds.h"
#include "units/units.h"
#include "coop_enemies.h"
#include "coop_pickups.h"
#include "coop_vehicles.h"
#include "coop_spectate.h"
#include "coop_sound_sync.h"
#include "network_coop.h"
#include "achievements.h"
#include "vehicle_riding.h"
#include "network_distributed.h"
#include "../src/server_events.h" /* port: port/linux/src/server_events.c */
#include "../src/server_json.h" /* port: port/linux/src/server_json.c */
#include "../src/server_log.h" /* port: port/linux/src/server_log.c */

/* players.c's ownership helpers, absent from its original header. */
void network_player_detach_unit(long player_index);
void local_player_set_player_index(short local_player_index, long player_index);

/* ---------- constants */

/* A joining player with nobody to spectate yet watches the host's view
from this far behind and above the host's eyes, easing a fraction of the way
toward it each tick. */
#define WATCH_HOST_DISTANCE 3.0f
#define WATCH_HOST_HEIGHT 1.0f
#define WATCH_HOST_FOLLOW 0.2f

/* hud.c's NUMBER_OF_PLAYER_RESPAWN_FAILURES: none, combat, enemies,
moving, vehicle (a change there is one here) */
#define NUMBER_OF_RESPAWN_FAILURES 5
/* where distributed_coop_presentation.skip_voters carries the respawn's
failure, its count, and (its top bit) the players' camera taken by the
scripts (player_camera_control) */
#define PRESENTATION_RESPAWN_FAILURE_SHIFT 4
#define PRESENTATION_RESPAWN_FAILURE_MASK 0x07
#define PRESENTATION_SKIP_VOTERS_MASK 0x0F
#define PRESENTATION_CAMERA_LOCKED_BIT 0x80
/* distributed_coop_presentation.skip_votes' top bit (port; the count below
it): the host's camera is the eyes of camera_object_index, a unit (its
player's first person, or the scripts' first-person camera), which a client
then looks through on its own copy of the unit. A host without it: as
filmed (camera_object_offset, from where it is to the camera) */
#define PRESENTATION_EYES_BIT 0x80
#define PRESENTATION_SKIP_VOTES_MASK 0x7F

/* how often the host sends again the state a client that joined since, or
missed a message, would lack (host_resend) */
#define OBJECT_REFRESH_TICKS (2 * TICKS_PER_SECOND)

/* the screen effect a client takes from its host: the rasterizer's
convolution types (none, blur, warp) and video overbright modes
(rasterizer_xbox_screen_effect.c), and at most this many extra convolution
passes, more than any script asks for */
#define SCREEN_EFFECT_CONVOLUTION_TYPES 3
#define SCREEN_EFFECT_OVERBRIGHT_MODES 3
#define SCREEN_EFFECT_MAXIMUM_EXTRA_PASSES 8

enum
{
	/* the farthest an object the cutscene camera films can be from it
	(camera_object_get) */
	CAMERA_OBJECT_DISTANCE = 8,
	/* a client ends the cinematic after this long without hearing from the host */
	PRESENTATION_SILENCE_TICKS = 2 * TICKS_PER_SECOND,
	/* A client plays the host's presentations (its cutscene camera, fades,
	letterbox) one a tick, this many ticks behind the newest it has, so a
	datagram a little late still arrives before its tick is played. (port:
	none behind left nothing new to play on a tick whose datagram came late,
	and two the next: the camera stood, then jumped, through every cutscene's
	moves. The Banshee of The Maw's opening was no nearer the host's for it.) */
	PRESENTATION_DELAY_TICKS = 2,
	PRESENTATION_BUFFER_COUNT = 8,
	/* the field of view (radians) is sent as a word, scaled by this */
	FIELD_OF_VIEW_SCALE = 10000,

	MAXIMUM_QUEUED_EVENTS = 128,
	/* each event is sent in this many ticks' messages */
	EVENT_SENDS = 3,
	/* (port) after the host reverts (a skipped cutscene, a revert to a
	checkpoint) its events and inventories go on the reliable stream this
	long: its datagrams of the new world are dropped by a client till the
	checkpoint and the objects' snapshot ahead of them on the stream have
	come, longer than an event's three sends, and the stops of a skipped
	cutscene's music, the attachments and the weapons the scripts gave were
	lost with them (network_coop_host_settling) */
	REVERT_RELIABLE_TICKS = 3 * TICKS_PER_SECOND,
	/* how long the players must have had their controls, out of a
	cutscene, before a level's opening is over (coop_opening_update) */
	COOP_OPENING_CONTROL_TICKS = 2 * TICKS_PER_SECOND,
	/* the most custom animations resent a refresh (host_resync_unit_animations) */
	MAXIMUM_ANIMATION_RESYNCS = 32,
	/* a client's events held for the presentation of their host tick
	(client_pending_events): a few ticks' worth */
	MAXIMUM_PENDING_EVENTS = 256,

	/* the size of devices.c's device group array (devices_initialize's;
	every index into the arrays below is checked against this too) */
	MAXIMUM_DEVICE_GROUPS = 1024,
	/* a changed group is sent in this many ticks' messages */
	DEVICE_GROUP_SENDS = 3,
	/* unchanged groups sent each tick, in rotation */
	DEVICE_GROUP_REFRESHES_PER_TICK = 8,

	OBJECT_NAMES_INTERVAL_TICKS = TICKS_PER_SECOND / 2,
	OBJECT_NAME_BYTES = MAXIMUM_OBJECT_NAMES_PER_SCENARIO / 8,
	/* the types network_objects.c syncs; the object names sync skips them */
	NETWORKED_OBJECT_TYPES = _object_mask_biped | _object_mask_vehicle | _object_mask_weapon | _object_mask_equipment,

	/* a player with no input for longer than this is away from the controls:
	every player's fire hurts them */
	FRIENDLY_FIRE_AWAY_TICKS = 70 * TICKS_PER_SECOND,
	/* the host forgets a client's skip vote it hasn't heard again for this long */
	SKIP_VOTE_HELD_TICKS = TICKS_PER_SECOND,
	/* After a skip the cutscene stays skippable until the script reaches
	cinematic_skip_stop; votes still in flight must not skip it again. */
	SKIP_COOLDOWN_TICKS = 2 * TICKS_PER_SECOND,

	/* a Pelican's Warthog drop: one Warthog for every this many players,
	at most this many in all */
	PLAYERS_PER_DROPPED_VEHICLE = 4,
	MAXIMUM_DROPPED_VEHICLES = 5,
};

/* (devices.c's literal count: a change there is one here) */
typedef char device_groups_count_assert[MAXIMUM_DEVICE_GROUPS == 1024 ? 1 : -1];

/* distributed_coop_event.kind */
enum
{
	_coop_event_sound,
	_coop_event_title,
	_coop_event_hud,
	_coop_event_player_effect,
	_coop_event_nav_point,
	_coop_event_unit_animation,
	_coop_event_scenery_animation,
	_coop_event_effect,
	_coop_event_attach,
	/* the host skipped the cutscene: a client stops its dialogue */
	/* the host reverted to its last saved state */
	_coop_event_reverted,
	/* a unit opened (value TRUE) or closed: a dropship's doors */
	_coop_event_unit_open,
	/* a breakable surface broke: value its index, frame its BSP, reals the
	damage's epicenter */
	_coop_event_surface_broken,
	/* (port) the custom animation a unit plays, again every refresh (as
	_coop_event_unit_animation, at its frame): a copy that had not been made
	when it began (a level's opening) or lost it plays it; one playing it
	already is left be. A client without it ignores it */
	_coop_event_unit_animation_resync,
	/* (port, network version 52) a scenery's animation, again every refresh
	(as _coop_event_scenery_animation, at its frame): a copy made since it
	began, or one that lost it, plays it; one playing it already is left be */
	_coop_event_scenery_animation_resync,
	/* (port, network version 55) the scripts' tint of the models'
	reflections (rasterizer_model_ambient_reflection_tint: d20's opening
	sets it so the Chief's visor and armour shine in the dark; a client's
	stayed none, the visor black and the armour flat), red, green and blue
	in reals, alpha in value (of REFLECTION_TINT_ALPHA_SCALE); every refresh
	again */
	_coop_event_reflection_tint,
	/* (port, network version 58) an achievement a player earned (value: its
	number, target: the player's index), for the machine whose player it is
	(port/linux/game/achievements.c); sent alone on the reliable stream, and
	outside the events' numbering */
	_coop_event_achievement,
};
#define REFLECTION_TINT_ALPHA_SCALE 4096.0f

/* distributed_coop_event.type of an effect: at a cutscene flag (value), or on
an object's marker (value: its index in the object's model's markers) */
enum
{
	_coop_effect_at_flag,
	_coop_effect_on_marker,
};

/* distributed_coop_event.type of an attach event */
enum
{
	_coop_attach,
	_coop_detach,
};

/* which of a device's two groups an entry is */
enum
{
	_device_group_role_power,
	_device_group_role_position,
};

/* distributed_coop_presentation.flags */
enum
{
	_presentation_cinematic_bit = 0,
	_presentation_letterbox_bit,
	_presentation_fading_out_bit,
	_presentation_skippable_bit,
	_presentation_show_hud_bit,
	_presentation_show_help_text_bit,
	_presentation_timer_paused_bit,
	_presentation_timer_enabled_bit,
};

/* ---------- structures */

struct distributed_coop_presentation
{
	byte flags;
	byte fade_color[3];
	short fade_ticks;
	/* ticks since the fade began, capped at SHORT_MAX */
	short fade_elapsed;
	/* the host's game time when the fade began; a new value means a new fade */
	long fade_start_time;
	real_point3d camera_position;
	struct distributed_vector camera_forward;
	struct distributed_vector camera_up;
	word camera_field_of_view;
	/* the skip vote: machines that voted, out of how many (the host's
	press, and the host alone: no client reads them). skip_voters' high
	four bits (port) are why the dead cannot respawn yet
	(PRESENTATION_RESPAWN_FAILURE_SHIFT: players_respawn_coop's
	respawn_failure), which a dead client's HUD names as split screen's
	does; a host without them sends a count of 0 or 1 there, none */
	byte skip_votes;
	byte skip_voters;
	/* the scripts' HUD settings (hud_unit.c, hud_weapon.c) */
	long unit_hud_flags;
	long weapon_hud_flags;
	/* the script timer (hud_messaging.c); the clocks agree, so its
	reference time means the same on every machine */
	long timer_reference_time;
	short timer_ticks;
	short timer_flash_cutoff;
	short timer_x;
	short timer_y;
	short timer_corner;
	/* whether the scripts have the host's camera (camera_control): else a
	cutscene leaves it with the player, and a client spectates */
	byte camera_scripted;
	/* whether the scripts hold the players' controls (player_enable_input) */
	byte input_disabled;
	/* the object the camera films (camera_object_get) and the camera's
	offset from it: a client puts its camera by its own copy, which its
	timing may have a tick from the host's */
	long camera_object_index;
	real_vector3d camera_object_offset;
	/* whether the scripts' screen shake is running on the host. A client
	whose shake outlives it (the stop was skipped with a cutscene, or lost)
	ends its own. */
	byte scripted_shake;
	/* whether the scripts have set the players' maximum vitality, and to
	what (network_coop_set_players_vitality) */
	byte players_vitality_set;
	/* the cluster the scripts keep active (object_pvs_activate) plus one,
	0 for none: a cutscene filmed far from every player (b30's Elite at the
	shaft door) is active on the clients too. Plus one so the zeroed padding
	of a host without it reads as none. */
	short activating_cluster;
	real players_maximum_body_vitality;
	real players_maximum_shield_vitality;
	/* which teams are allies and friends (game_allegiance.c): the scripts
	make them, so a client's would leave the marines its enemies */
	unsigned long ally_teams[GAME_ALLEGIANCE_BITVECTOR_LONGS];
	unsigned long friendly_teams[GAME_ALLEGIANCE_BITVECTOR_LONGS];
};

struct distributed_coop_presentation_message
{
	struct distributed_message_header header;
	struct distributed_coop_presentation presentation;
};

/* Something that happens once. Which fields mean what depends on the kind:

	sound             type: _coop_sound_ kind; tag_index; object_index (the source, or NONE); reals[0]: scale;
	                  target: a looping sound's start that the host resends, one that plays once,
	                  how many milliseconds ago it started it (NONE: just now; coop_sound_sync.c)
	title             value: title index; reals[0]: delay in seconds
	hud               type: _coop_hud_ kind; value
	player_effect     type: _coop_player_effect_ kind; reals: the function's arguments
	nav_point         type: _coop_nav_point_ kind; value: nav index (NONE to deactivate);
	                  target: team or unit; object_index: cutscene flag or object; reals[0]: offset
	unit_animation    object_index: unit; tag_index: graph (NONE: stop); value: animation;
	                  frame; interpolate
	scenery_animation object_index, name_index, definition_index: the scenery; tag_index: graph;
	                  value: animation; frame */
struct distributed_coop_event
{
	byte kind;
	byte type;
	word number;
	short value;
	short frame;
	short name_index;
	byte interpolate;
	byte pad;
	long object_index;
	long target;
	long tag_index;
	long definition_index;
	real reals[3];
};

struct distributed_coop_events_message
{
	struct distributed_message_header header;
	struct distributed_coop_event events[MAXIMUM_QUEUED_EVENTS];
};

/* A device group's state. group_index is set for a scenario group. For a
device's own group it is NONE, and the device is found by name_index, or
(unnamed) by object_index and definition_index. */
struct distributed_coop_device_group
{
	short group_index;
	short name_index;
	long object_index;
	long definition_index;
	byte role;
	byte flags;
	/* counts the host's immediate sets (wraps at 256) */
	byte snaps;
	/* sent because it changed, rather than in the rotation */
	byte changed;
	real value;
};

#define MAXIMUM_DEVICE_GROUPS_PER_MESSAGE 64

struct distributed_coop_device_groups_message
{
	struct distributed_message_header header;
	struct distributed_coop_device_group groups[MAXIMUM_DEVICE_GROUPS];
};

/* one bit per scenario object name: whether the host has that object */
struct distributed_coop_object_names
{
	short structure_bsp_index;
	short name_count;
	byte present[OBJECT_NAME_BYTES];
};

struct distributed_coop_object_names_message
{
	struct distributed_message_header header;
	struct distributed_coop_object_names names;
};

/* Where one of the host's scenery or machines is. Scripts move them (a
cutscene's drop pod) and nothing else tells a client. Found as the
scenery animations' are (object_find). */
struct distributed_coop_object_transform
{
	short name_index;
	short pad;
	long object_index;
	long definition_index;
	real_point3d position;
	struct distributed_vector forward;
	struct distributed_vector up;
};

#define MAXIMUM_OBJECT_TRANSFORMS_PER_MESSAGE 64
#define COOP_MOVED_OBJECTS (_object_mask_scenery | _object_mask_machine)

struct distributed_coop_object_transforms_message
{
	struct distributed_message_header header;
	struct distributed_coop_object_transform transforms[MAXIMUM_OBJECT_TRANSFORMS_PER_MESSAGE];
};

/* How one of the host's objects looks: the permutation of each region of
its model (NONE for none) and its scale. The scripts change them (a
helmet off, a ship scaled) and so does damage. */
struct distributed_coop_object_look
{
	short name_index;
	/* (port) a vehicle's hatches as the host's are (a Banshee's canopy, a
	dropship's doors): UNIT_HATCHES_OPEN while opening or held open,
	UNIT_HATCHES_CLOSED while closing or held shut, UNIT_HATCHES_IDLE for
	neither; 0, from a host without it (whose padding this was, sent as 0),
	or for anything else: none. Its name is the padding's still, the format
	older builds read (tools/network_format.py) */
	short pad;
	long object_index;
	long definition_index;
	byte region_permutations[MAXIMUM_REGIONS_PER_OBJECT];
	real scale;
	/* (port, network version 53) a cutscene's character, a unit neither a
	player's nor an actor's (UNIT_LOOK_CHARACTER; NONE each for anything
	else): the vehicle seat its scripts put it in (vehicle_load_magic: a10's
	bridge crew in their chairs), its face (unit_set_emotion's frame of its
	seat's emotions, or unit_set_emotion_animation's animation) and its
	stance (unit_set_seat); and the base animation it plays, out of a custom
	one (the permutation of an idle it chose, which a client's copy, choosing
	its own, chose otherwise: Keyes and the Chief stood differently) */
	long vehicle_index;
	short seat_index;
	short emotion_animation_index;
	char emotion_index;
	char magic_seat_index;
	short animation_index;
	/* (port, network version 54) a vehicle the host's scripts fly
	(UNIT_LOOK_POWERED): its functions' inputs (A to D in), out of 255. A
	recording's controls drive them on the host (its engine's glow, the
	colours they set: The Maw's Banshee's canards red); its copy here, moved
	by the host's states, has none, and they stayed at rest. */
	byte function_values[NUMBER_OF_INCOMING_OBJECT_FUNCTIONS];
};

#define MAXIMUM_OBJECT_LOOKS_PER_MESSAGE 64

/* distributed_coop_object_look.pad: a unit's hatches */
enum
{
	UNIT_HATCHES_NONE = 0,
	UNIT_HATCHES_OPEN,
	UNIT_HATCHES_CLOSED,
	/* a vehicle neither opening nor closing: shut (a client before this
	value ignores it) */
	UNIT_HATCHES_IDLE,
};
/* (port, network version 51) the hatches are the low byte; above them, a
vehicle the host's scripts fly without a driver (recording_play: The Maw's
cinematic Banshee), actively controlled, whose seats power up as a driver's
would: its engine's glow and the colours its seat power sets (the Banshee's
canards red, not blue at rest) */
#define UNIT_LOOK_HATCHES_MASK 0x00FF
#define UNIT_LOOK_POWERED 0x0100
/* (port, network version 52) a unit not a player's the host's scripts hold
still (unit_suspended: a cutscene's character set at its flag, a pilot in
the a10 bridge's chair): neither falling nor pushed out of where it was put,
which a copy not held still was, sometimes out of sight */
#define UNIT_LOOK_SUSPENDED 0x0200
/* (port, network version 53) the look's character fields are a cutscene
character's (above), and what more the scripts set on it: its eyes not
blinking (unit_can_blink) and its aim apart from its body
(unit_aim_without_turning) */
#define UNIT_LOOK_CHARACTER 0x0400
#define UNIT_LOOK_CANNOT_BLINK 0x0800
#define UNIT_LOOK_AIM_WITHOUT_TURNING 0x1000
/* the flags traced as they change */
#define UNIT_LOOK_TRACED (UNIT_LOOK_HATCHES_MASK | UNIT_LOOK_POWERED | UNIT_LOOK_SUSPENDED)

struct distributed_coop_object_looks_message
{
	struct distributed_message_header header;
	struct distributed_coop_object_look looks[MAXIMUM_OBJECT_LOOKS_PER_MESSAGE];
};

/* a client's pause menu request (once its skip vote: the message's number
is kept), REVERT TO SAVED or its skip key's, for the host to do: sent in
PAUSE_REQUEST_REPEAT_TICKS ticks' messages in case one is lost, numbered so
that the host does each once */
struct distributed_coop_skip_vote
{
	byte request;
	byte sequence;
	byte pad[2];
};

struct distributed_coop_skip_vote_message
{
	struct distributed_message_header header;
	struct distributed_coop_skip_vote vote;
};

/* ---------- globals */

/* client: the cinematic it started to match the host's */
static struct
{
	boolean cinematic_started;
	/* looking through the host's camera: its scripted cutscene camera, or
	its view for a player with nothing else to look at */
	boolean host_camera;
	/* the eased view behind the host, used while there is nothing else to
	watch (watching_host_valid is FALSE until it is first set) */
	boolean watching_host_valid;
	/* the object the host's cutscene camera is placed relative to, here
	(NONE: none), which the camera is drawn moving with between ticks */
	long camera_object_index;
	/* the unit whose eyes the host's scripts' camera is (camera_set_first_person),
	as this machine's scripted first-person camera, which is not drawn in its
	own way (render_objects.c's object_is_first_person_camera); NONE for none */
	long first_person_unit_index;
	/* the host's own view on the last two ticks played, drawn instead of
	this machine's while view_active (network_coop_client_host_view): while
	the host's scripts hold the camera (client_host_view_wanted) */
	boolean view_active;
	boolean view_previous_valid;
	struct network_coop_view view_previous;
	struct network_coop_view view_latest;
	/* the presentation the view was last recorded from, recorded again on a
	tick with none newer to play (client_view_hold) */
	struct distributed_coop_presentation view_source;
	boolean view_source_host_view;
	boolean view_source_valid;
	real_point3d watching_host_position;
	real_vector3d watching_host_forward;
	long heard_time;
	long fade_start_time;
	/* the host's presentations as they arrived, by the host's tick; the
	newest tick heard and the tick last played (nothing is played until
	one has been heard) */
	struct distributed_coop_presentation buffered[PRESENTATION_BUFFER_COUNT];
	long buffered_times[PRESENTATION_BUFFER_COUNT];
	boolean heard_any;
	boolean playing;
	long newest_time;
	long played_time;
} coop_presentation;

/* host: events still to be sent; client: the last one applied */
static struct
{
	struct distributed_coop_event events[MAXIMUM_QUEUED_EVENTS];
	short sends[MAXIMUM_QUEUED_EVENTS];
	short count;
	word next_number;
	word applied_number;
	boolean applied_any;
} coop_events;

/* host: the ticks [from, until) after its last revert, whose events and
inventories go reliably (REVERT_RELIABLE_TICKS; a new map's clock starts
before from) */
static struct
{
	long from;
	long until;
} host_settling = { NONE, NONE };

/* A level's opening: whether its first cutscene camera point has been set,
and how long the players have had their controls (network_coop_opening_camera) */
static struct
{
	boolean camera_set;
	boolean control_given;
	long control_ticks;
} coop_opening;

/* client: the events heard ahead of the presentation being played, each
with the host tick it was sent on, applied as that tick's presentation is
(client_play_pending_events): a cutscene's lines, titles and animations
then start on the tick of its camera and fades, as on the host, not the
presentation's delay before them */
static struct
{
	struct distributed_coop_event events[MAXIMUM_PENDING_EVENTS];
	long host_times[MAXIMUM_PENDING_EVENTS];
	short count;
} client_pending_events;

/* host: each device group as last sent, indexed by group */
static struct
{
	/* false until the first tick, which records the map's starting state */
	boolean started;
	real values[MAXIMUM_DEVICE_GROUPS];
	byte flags[MAXIMUM_DEVICE_GROUPS];
	byte snaps[MAXIMUM_DEVICE_GROUPS];
	/* ticks this group is still to be sent as a change */
	byte sends[MAXIMUM_DEVICE_GROUPS];
	/* immediate sets so far (devices.c calls network_coop_note_device_snap) */
	byte snap_counts[MAXIMUM_DEVICE_GROUPS];
	/* whether this group has changed since the map loaded */
	boolean moved[MAXIMUM_DEVICE_GROUPS];
	short refresh_next, moved_refresh_next;
	struct distributed_coop_device_groups_message message;
} host_devices;

/* The players' maximum vitality, once the scripts have set a player's: on
the host as they set it, on a client as the host's presentation has it.
Every player's unit is kept at it, a new one included. */
static struct
{
	boolean set;
	real maximum_body;
	real maximum_shield;
} players_vitality;

/* host: the client machines it had last tick. On the tick a new one
appears, and every OBJECT_REFRESH_TICKS, the state a client that joined
since would lack is sent again (refresh), and on the join every device that
has moved since the map loaded too (joined). */
static struct
{
	long machines[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short machine_count;
	boolean joined;
	boolean refresh;
} host_resend;

/* Checkpoints restore player_data, but not the live machines' player
table. A team wipe may rewind only while both still name the saved team. */
struct coop_checkpoint_players
{
	long players[MAXIMUM_TRACKED_PLAYERS];
	long machine_players[HALO_PORT_MAXIMUM_NETWORK_MACHINES][MAXIMUM_LOCAL_PLAYERS];
	short count;
	boolean valid;
};

static struct coop_checkpoint_players checkpoint_players;

/* client: the host's snap count last seen for each of its groups */
static struct
{
	byte snaps[MAXIMUM_DEVICE_GROUPS];
	boolean seen[MAXIMUM_DEVICE_GROUPS];
} client_devices;

/* client: the script sounds (impulse ones: dialogue) it played lately,
which a skipped cutscene stops */
enum
{
	CLIENT_SCRIPT_SOUND_COUNT = 16,
};

static struct
{
	long definition_indices[CLIENT_SCRIPT_SOUND_COUNT];
	short next;
} client_script_sounds;

/* client: the object names that differed from the host's last time */
static byte client_names_differing[OBJECT_NAME_BYTES];

/* The cutscene skip: the host's press (voted), and whether a skip is
offered. (votes and voters, which the presentation still carries, are the
host's press and the host alone; the clients' times are kept unused, as an
older client's vote is no longer counted.) */
static struct
{
	boolean voted;
	boolean offered;
	short votes;
	short voters;
	long client_heard_times[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	long client_vote_times[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	/* host: no voting before this game time (set after a skip) */
	long cooldown_until;
	/* host: the vote passed and main_skip_cinematic was called once */
	boolean requested;
	/* host: the save the script makes as the cutscene becomes skippable is
	written (a skip reverts to it) */
	boolean skip_save_written;
} skip_vote;

/* the pause menu's requests: a client's to send (its last, and the ticks
left to send it in), and the host's record of the last done of each machine */
enum { PAUSE_REQUEST_REPEAT_TICKS = 3 };
static struct
{
	byte request;
	byte sequence;
	short ticks_left;
	byte done_sequences[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	boolean done_any[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
} pause_requests;

/* ---------- prototypes */

static void client_play_presentation(void);
static void client_play_pending_events(boolean all);
/* unit_scripting_commands.c */
void unit_scripting_set_current_vitality_of(long unit_index, real body_vitality, real shield_vitality);
/* port_config.c */
int config_boolean(char const *name);
long config_integer(char const *name);
char const *config_string(char const *name);
int halo_server_mode(void);
/* p2p_lobby.c: chosen visibility, independent of listing transport state */
int p2p_hosting_listed(void);

/* ---------- private code */

static boolean coop_game(
	void)
{
	return network_coop_active();
}

static boolean coop_host(
	void)
{
	return game_connection() == _game_connection_network_server && coop_game();
}

static boolean coop_client(
	void)
{
	return game_connection() == _game_connection_network_client && coop_game();
}

/* host: sends count entries of entry_size in message to every client */
static void send_to_clients(
	void *message,
	byte type,
	short count,
	word entry_size)
{
	distributed_send(message, type, count, (word)(sizeof(struct distributed_message_header) + count * entry_size),
		_distributed_to_clients);
}

/* host, each tick: whether a client machine joined since the last, and so
whether to resend this tick (host_resend) */
static void host_resend_update(
	void)
{
	long machines[HALO_PORT_MAXIMUM_NETWORK_MACHINES];
	short count = distributed_client_machines(machines, HALO_PORT_MAXIMUM_NETWORK_MACHINES);
	short index, known;

	host_resend.joined = FALSE;
	for (index = 0; index < count && !host_resend.joined; index++)
	{
		for (known = 0; known < host_resend.machine_count && host_resend.machines[known] != machines[index]; known++)
			;
		host_resend.joined = known == host_resend.machine_count;
	}
	csmemcpy(host_resend.machines, machines, count * sizeof(machines[0]));
	host_resend.machine_count = count;
	host_resend.refresh = host_resend.joined || game_time_get() % OBJECT_REFRESH_TICKS == 0;
	if (host_resend.joined)
		error(_error_silent, "co-op: a machine joined; resending the game's state");
}

/* whether the object is a player's unit or carries one (scripts never delete those) */
static boolean object_holds_player(
	long object_index)
{
	long child_index;

	if (player_index_from_unit_index(object_index) != NONE)
		return TRUE;
	for (child_index = object_get(object_index)->object.first_child_object_index; child_index != NONE;
		child_index = object_get(child_index)->object.next_object_index)
	{
		if (object_holds_player(child_index))
			return TRUE;
	}

	return FALSE;
}

/* the object type a scenario object name refers to, or NONE */
static short object_name_type(
	short name_index)
{
	struct scenario *scenario = global_scenario_get();

	if (name_index < 0 || name_index >= scenario->object_names.count)
		return NONE;

	return TAG_BLOCK_GET_ELEMENT(&scenario->object_names, name_index, struct scenario_object_name)->runtime_object_type;
}

/* Client: finds the local copy of an object the host named, of one of the
types in type_mask, and returns its index (or NONE). An unnamed object sits
at the same object index on every machine; if its salt differs here,
matching the absolute index is enough, as long as the tag matches too. */
static long object_find(
	short name_index,
	long object_index,
	long definition_index,
	unsigned long type_mask)
{
	struct object_datum *object;

	if (name_index != NONE)
	{
		long named_index = object_index_from_name_index(name_index);

		object = named_index != NONE ? object_try_and_get_and_verify_type(named_index, type_mask) : NULL;
		if (object && object->definition_index == definition_index)
			return named_index;
		/* (port: a copy of the host's that its name does not lead to here, as
		the scripts made it there (object_create_anew: The Maw's
		banshee_cinematic): by its index, which is the host's) */
		if (object_index == NONE)
			return NONE;
		object = object_try_and_get_and_verify_type(object_index, type_mask);
		return object && object->definition_index == definition_index &&
			(object->object.name_index == NONE || object->object.name_index == name_index) ? object_index : NONE;
	}
	if (object_index == NONE)
		return NONE;
	object = object_try_and_get_and_verify_type(object_index, type_mask);
	if (!object)
	{
		struct object_iterator iterator;
		struct object_datum *candidate;

		object_iterator_new(&iterator, type_mask, 0);
		while (!object && (candidate = object_iterator_next(&iterator)) != NULL)
		{
			if ((iterator.index & 0xFFFF) == (object_index & 0xFFFF))
			{
				object = candidate;
				object_index = iterator.index;
			}
		}
	}
	if (!object || object->definition_index != definition_index ||
		(name_index == NONE && object->object.name_index != NONE))
	{
		return NONE;
	}

	return object_index;
}

/* host: a new event, filled in by the caller; NULL if it isn't wanted or the queue is full */
static struct distributed_coop_event *event_new(
	byte kind)
{
	struct distributed_coop_event *event;

	if (!coop_host())
		return NULL;
	if (coop_events.count == MAXIMUM_QUEUED_EVENTS)
	{
		error(_error_silent, "co-op: event queue full; an event of kind %d is not sent", kind);
		return NULL;
	}
	event = &coop_events.events[coop_events.count];
	csmemset(event, 0, sizeof(*event));
	event->kind = kind;
	event->number = ++coop_events.next_number;
	event->object_index = NONE;
	event->target = NONE;
	event->tag_index = NONE;
	event->definition_index = NONE;
	event->name_index = NONE;
	coop_events.sends[coop_events.count] = 0;
	coop_events.count++;

	return event;
}

static void host_send_events(
	void)
{
	struct distributed_coop_events_message message;
	short index;

	if (!coop_events.count)
		return;
	/* (port: just reverted, each once on the reliable stream, behind the
	checkpoint and the snapshot, so that none is lost before a client is in
	the new world: network_coop_host_settling) */
	if (network_coop_host_settling())
	{
		short limit = RELIABLE_ENTRIES(struct distributed_coop_event);
		short first;

		for (first = 0; first < coop_events.count; first += limit)
		{
			short count = (short)MIN(limit, coop_events.count - first);

			csmemcpy(message.events, &coop_events.events[first], count * sizeof(message.events[0]));
			distributed_send(&message, _distributed_message_coop_events, count,
				(word)(sizeof(struct distributed_message_header) + count * sizeof(message.events[0])),
				_distributed_to_clients_reliably);
		}
		coop_events.count = 0;
		return;
	}
	csmemcpy(message.events, coop_events.events, coop_events.count * sizeof(message.events[0]));
	send_to_clients(&message, _distributed_message_coop_events, coop_events.count, sizeof(message.events[0]));
	/* drop the ones sent EVENT_SENDS times, keeping the rest in order */
	for (index = 0; index < coop_events.count; )
	{
		if (++coop_events.sends[index] < EVENT_SENDS)
		{
			index++;
			continue;
		}
		coop_events.count--;
		csmemmove(&coop_events.events[index], &coop_events.events[index + 1],
			(coop_events.count - index) * sizeof(coop_events.events[0]));
		csmemmove(&coop_events.sends[index], &coop_events.sends[index + 1],
			(coop_events.count - index) * sizeof(coop_events.sends[0]));
	}
}

/* Fills in the group's value, flags and snap count. Returns FALSE if the
group doesn't exist. */
static boolean device_group_state(
	short group_index,
	struct distributed_coop_device_group *entry)
{
	word flags;
	boolean runtime;

	if (group_index < 0 || group_index >= MAXIMUM_DEVICE_GROUPS ||
		!device_group_network_get(group_index, &entry->value, &flags, &runtime))
	{
		return FALSE;
	}
	entry->flags = (byte)flags;
	entry->snaps = host_devices.snap_counts[group_index];
	entry->changed = FALSE;

	return TRUE;
}

/* Host: lists every device group, scenario groups first, then each device's
own groups. group_indices gets each entry's group index. Returns the count. */
static short device_group_entries(
	struct distributed_coop_device_group *entries,
	short *group_indices)
{
	struct scenario *scenario = global_scenario_get();
	struct object_iterator iterator;
	struct device_datum *device;
	short count = 0, group_index;

	for (group_index = 0; group_index < scenario->device_groups.count && count < MAXIMUM_DEVICE_GROUPS; group_index++)
	{
		struct distributed_coop_device_group *entry = &entries[count];

		entry->group_index = group_index;
		entry->name_index = NONE;
		entry->object_index = NONE;
		entry->definition_index = NONE;
		entry->role = _device_group_role_power;
		if (device_group_state(group_index, entry))
			group_indices[count++] = group_index;
	}
	object_iterator_new(&iterator, _object_mask_device, 0);
	while ((device = object_iterator_next(&iterator)) != NULL)
	{
		short groups[2];
		short role;

		groups[_device_group_role_power] = device->device.power_group_index;
		groups[_device_group_role_position] = device->device.position_group_index;
		for (role = 0; role < NUMBEROF(groups) && count < MAXIMUM_DEVICE_GROUPS; role++)
		{
			struct distributed_coop_device_group *entry = &entries[count];
			real value;
			word flags;
			boolean runtime;

			/* scenario groups were listed above */
			if (!device_group_network_get(groups[role], &value, &flags, &runtime) || !runtime)
				continue;
			entry->group_index = NONE;
			entry->name_index = device->object.name_index;
			entry->object_index = iterator.index;
			entry->definition_index = device->definition_index;
			entry->role = (byte)role;
			if (device_group_state(groups[role], entry))
				group_indices[count++] = groups[role];
		}
	}

	return count;
}

/* client: the local group a host entry refers to, or NONE */
static short device_group_find(
	struct distributed_coop_device_group const *entry)
{
	struct device_datum *device;
	long device_index;
	real value;
	word flags;
	boolean runtime;
	short group_index;

	if (entry->group_index != NONE)
	{
		group_index = entry->group_index;
		return group_index >= 0 && group_index < global_scenario_get()->device_groups.count &&
			group_index < MAXIMUM_DEVICE_GROUPS &&
			device_group_network_get(group_index, &value, &flags, &runtime) && !runtime ? group_index : NONE;
	}
	device_index = object_find(entry->name_index, entry->object_index, entry->definition_index, _object_mask_device);
	if (device_index == NONE)
		return NONE;
	device = object_get_and_verify_type(device_index, _object_mask_device);
	switch (entry->role)
	{
	case _device_group_role_power: group_index = device->device.power_group_index; break;
	case _device_group_role_position: group_index = device->device.position_group_index; break;
	default: return NONE;
	}

	return group_index >= 0 && group_index < MAXIMUM_DEVICE_GROUPS &&
		device_group_network_get(group_index, &value, &flags, &runtime) && runtime ? group_index : NONE;
}

/* host: sends the groups that changed, plus the next few in each rotation:
one through every group, and a quicker one through the groups that have
moved since the map loaded. A late joiner loaded the same map, so those are
the ones it lacks, and a level's few moved devices (a light bridge) reach it
within a tick or two instead of after a pass through hundreds. */
static void host_send_device_groups(
	void)
{
	static short group_indices[MAXIMUM_DEVICE_GROUPS];
	struct distributed_coop_device_group *entries = host_devices.message.groups;
	short count = device_group_entries(entries, group_indices);
	short moved_count = 0, moved_index = 0;
	short index, sent = 0;

	for (index = 0; index < count; index++)
	{
		struct distributed_coop_device_group const *entry = &entries[index];
		short group_index = group_indices[index];

		if (!host_devices.started ||
			entry->value != host_devices.values[group_index] ||
			entry->flags != host_devices.flags[group_index] ||
			entry->snaps != host_devices.snaps[group_index])
		{
			host_devices.values[group_index] = entry->value;
			host_devices.flags[group_index] = entry->flags;
			host_devices.snaps[group_index] = entry->snaps;
			/* clients loaded the same map, so the starting state isn't sent */
			if (host_devices.started)
			{
				host_devices.sends[group_index] = DEVICE_GROUP_SENDS;
				host_devices.moved[group_index] = TRUE;
			}
		}
		if (host_devices.moved[group_index])
			moved_count++;
	}
	if (host_devices.refresh_next >= count)
		host_devices.refresh_next = 0;
	if (host_devices.moved_refresh_next >= moved_count)
		host_devices.moved_refresh_next = 0;
	for (index = 0; index < count; index++)
	{
		struct distributed_coop_device_group *entry = &entries[index];
		short group_index = group_indices[index];
		boolean refresh = (index - host_devices.refresh_next + count) % count < DEVICE_GROUP_REFRESHES_PER_TICK;

		if (host_devices.moved[group_index])
		{
			refresh = refresh || host_resend.joined ||
				(moved_index - host_devices.moved_refresh_next + moved_count) % moved_count < DEVICE_GROUP_REFRESHES_PER_TICK;
			moved_index++;
		}
		entry->changed = host_devices.sends[group_index] != 0;
		if (entry->changed)
			host_devices.sends[group_index]--;
		else if (!refresh)
			continue;
		entries[sent++] = *entry;
	}
	host_devices.started = TRUE;
	host_devices.refresh_next = count ? (short)((host_devices.refresh_next + DEVICE_GROUP_REFRESHES_PER_TICK) % count) : 0;
	host_devices.moved_refresh_next = moved_count ?
		(short)((host_devices.moved_refresh_next + DEVICE_GROUP_REFRESHES_PER_TICK) % moved_count) : 0;
	/* (in messages of at most MAXIMUM_DEVICE_GROUPS_PER_MESSAGE, since a
	message counts its entries in a byte: each moved to the front, where the
	message's entries begin, over those already sent) */
	for (index = 0; index < sent; index += MAXIMUM_DEVICE_GROUPS_PER_MESSAGE)
	{
		short message_count = (short)MIN(sent - index, MAXIMUM_DEVICE_GROUPS_PER_MESSAGE);

		if (index > 0)
			csmemcpy(entries, &entries[index], message_count * sizeof(entries[0]));
		send_to_clients(&host_devices.message, _distributed_message_coop_device_groups, message_count,
			sizeof(entries[0]));
	}
}

/* Where one of the host's devices is: its position (open, closed, how far
up an elevator has gone) and power, which the device groups' values only
aim it at. Found as the scenery animations' are (object_find). */
struct distributed_coop_device_state
{
	short name_index;
	byte moving;
	byte pad;
	long object_index;
	long definition_index;
	real position;
	real power;
};

#define MAXIMUM_DEVICE_STATES_PER_MESSAGE 64

struct distributed_coop_device_states_message
{
	struct distributed_message_header header;
	struct distributed_coop_device_state states[MAXIMUM_DEVICE_STATES_PER_MESSAGE];
};

/* a client puts its device where the host's is when the host's is at rest
there, or when the two are this far apart while it moves (of the device's
travel, 0 to 1) */
#define DEVICE_POSITION_TOLERANCE 0.03f

/* host: each device's position and power as last sent, by its absolute
index, and whether they have changed since the map placed it */
static struct
{
	long object_index;
	boolean moved;
	real position;
	real power;
} host_sent_devices[MAXIMUM_OBJECTS_PER_MAP];

/* host: the structure BSP each client player's machine last said it has,
NONE before its first input */
static short host_player_structure_bsps[MAXIMUM_TRACKED_PLAYERS];

/* host: each player's friendly fire, by the player's absolute index: whether
they chose to play without it, the buttons of their last input, and the ticks
since an input showed them at the controls */
static struct friendly_fire_player
{
	long player_index;
	boolean declined;
	unsigned long control_flags;
	long idle_ticks;
} host_friendly_fire[MAXIMUM_TRACKED_PLAYERS];

/* host, each tick: the devices that moved or changed power (and, with the
resent state, all that ever have) */
static void host_send_device_states(
	void)
{
	struct distributed_coop_device_states_message message;
	struct object_iterator iterator;
	struct device_datum *device;
	short count = 0;

	object_iterator_new(&iterator, _object_mask_device, 0);
	while ((device = object_iterator_next(&iterator)) != NULL)
	{
		short absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.index);
		struct distributed_coop_device_state *state;
		boolean changed;

		if (absolute_index < 0 || absolute_index >= MAXIMUM_OBJECTS_PER_MAP)
			continue;
		if (host_sent_devices[absolute_index].object_index != iterator.index)
		{
			/* (as the map placed it, on every machine) */
			host_sent_devices[absolute_index].object_index = iterator.index;
			host_sent_devices[absolute_index].moved = FALSE;
			host_sent_devices[absolute_index].position = device->device.position;
			host_sent_devices[absolute_index].power = device->device.power;
			continue;
		}
		changed = host_sent_devices[absolute_index].position != device->device.position ||
			host_sent_devices[absolute_index].power != device->device.power;
		if (!changed && !(host_resend.refresh && host_sent_devices[absolute_index].moved))
			continue;
		host_sent_devices[absolute_index].moved = TRUE;
		host_sent_devices[absolute_index].position = device->device.position;
		host_sent_devices[absolute_index].power = device->device.power;
		state = &message.states[count++];
		state->name_index = device->object.name_index;
		state->moving = (byte)(device->device.position_velocity != 0.0f);
		state->pad = 0;
		state->object_index = iterator.index;
		state->definition_index = device->definition_index;
		state->position = device->device.position;
		state->power = device->device.power;
		if (count == MAXIMUM_DEVICE_STATES_PER_MESSAGE)
		{
			send_to_clients(&message, _distributed_message_coop_device_states, count, sizeof(message.states[0]));
			count = 0;
		}
	}
	if (count > 0)
		send_to_clients(&message, _distributed_message_coop_device_states, count, sizeof(message.states[0]));
}

/* host: where each scenery or machine was last sent, by its absolute
index, and whether it has moved since the map placed it */
static struct
{
	long object_index;
	boolean moved;
	real_point3d position;
	real_vector3d forward;
} host_sent_transforms[MAXIMUM_OBJECTS_PER_MAP];

/* host, each tick: the scenery and machines that moved (and, every
OBJECT_REFRESH_TICKS, all that ever have) */
static void host_send_object_transforms(
	void)
{
	struct distributed_coop_object_transforms_message message;
	struct object_iterator iterator;
	struct object_datum *object;
	short count = 0;

	object_iterator_new(&iterator, COOP_MOVED_OBJECTS, 0);
	while ((object = object_iterator_next(&iterator)) != NULL)
	{
		short absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.index);
		struct distributed_coop_object_transform *transform;
		boolean moving;

		if (object->object.parent_object_index != NONE || absolute_index < 0 || absolute_index >= MAXIMUM_OBJECTS_PER_MAP)
			continue;
		if (host_sent_transforms[absolute_index].object_index != iterator.index)
		{
			/* an object seen for the first time is where the map placed it, on
			every machine, so there is nothing to send yet */
			host_sent_transforms[absolute_index].object_index = iterator.index;
			host_sent_transforms[absolute_index].moved = FALSE;
			host_sent_transforms[absolute_index].position = object->object.position;
			host_sent_transforms[absolute_index].forward = object->object.forward;
			continue;
		}
		moving = distance_squared3d(&host_sent_transforms[absolute_index].position, &object->object.position) >= 0.0001f ||
			dot_product3d(&host_sent_transforms[absolute_index].forward, &object->object.forward) <= 0.9999f;
		if (!moving && !(host_resend.refresh && host_sent_transforms[absolute_index].moved))
			continue;
		host_sent_transforms[absolute_index].moved = TRUE;
		host_sent_transforms[absolute_index].position = object->object.position;
		host_sent_transforms[absolute_index].forward = object->object.forward;
		transform = &message.transforms[count++];
		transform->name_index = object->object.name_index;
		transform->pad = 0;
		transform->object_index = iterator.index;
		transform->definition_index = object->definition_index;
		transform->position = object->object.position;
		distributed_vector_pack(&object->object.forward, DISTRIBUTED_UNIT_SCALE, &transform->forward);
		distributed_vector_pack(&object->object.up, DISTRIBUTED_UNIT_SCALE, &transform->up);
		if (count == MAXIMUM_OBJECT_TRANSFORMS_PER_MESSAGE)
		{
			send_to_clients(&message, _distributed_message_coop_object_transforms, count, sizeof(message.transforms[0]));
			count = 0;
		}
	}
	if (count > 0)
		send_to_clients(&message, _distributed_message_coop_object_transforms, count, sizeof(message.transforms[0]));
}

/* host: how each object looked when last sent, by its absolute index, and
whether that has changed since it was made */
static struct
{
	long object_index;
	boolean changed;
	struct distributed_coop_object_look look;
} host_sent_looks[MAXIMUM_OBJECTS_PER_MAP];

static char const *coop_trace_tag(long object_index);

/* host: a vehicle's hatches as they are (UNIT_HATCHES_), from its
animation's state: opening or closing holds its last frame until another
state. Not one in a custom animation, which _coop_event_unit_animation_resync
gives. The event of unit_open or unit_close reached a copy only if it had it
then (a level's opening: The Maw's Banshee), and a copy opens of itself as
this machine puts its rider's seat right (unit_exit_seat_end) where the
host's never opened. */
static short host_unit_hatches(
	long object_index)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(object_index, _object_mask_vehicle);

	if (!unit)
		return UNIT_HATCHES_NONE;
	switch (unit->unit.animation.state)
	{
	case _unit_state_opening:
		return UNIT_HATCHES_OPEN;
	case _unit_state_closing:
		return UNIT_HATCHES_CLOSED;
	case _unit_state_user_animation:
		return UNIT_HATCHES_NONE;
	default:
		return UNIT_HATCHES_IDLE;
	}
}

/* host: UNIT_LOOK_POWERED for a vehicle the host's scripts drive, and
UNIT_LOOK_SUSPENDED for a unit not a player's they hold still (above) */
static short host_unit_powered(
	long object_index)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(object_index, _object_mask_unit);
	short flags = 0;

	if (!unit)
		return 0;
	if (unit->object.type == _object_type_vehicle && TEST_FLAG(unit->unit.flags, _unit_actively_controlled_bit))
		flags |= UNIT_LOOK_POWERED;
	if (unit->unit.player_index == NONE && TEST_FLAG(unit->unit.flags, _unit_suspended_bit))
		flags |= UNIT_LOOK_SUSPENDED;
	return flags;
}

/* host: the scripts' reflection tint, as it changes and every refresh */
static void host_send_reflection_tint(
	void)
{
	static real_argb_color sent;
	static boolean sent_any = FALSE;
	struct distributed_coop_event *event;
	real_argb_color tint;

	if (!global_rasterizer_model_ambient_reflection_tint)
		return;
	tint = *global_rasterizer_model_ambient_reflection_tint;
	if (sent_any && csmemcmp(&sent, &tint, sizeof(tint)) == 0 && !host_resend.refresh)
		return;
	event = event_new(_coop_event_reflection_tint);
	if (!event)
		return;
	event->reals[0] = tint.red;
	event->reals[1] = tint.green;
	event->reals[2] = tint.blue;
	event->value = (short)PIN(tint.alpha * REFLECTION_TINT_ALPHA_SCALE, -32767.0f, 32767.0f);
	if (!sent_any || csmemcmp(&sent, &tint, sizeof(tint)) != 0)
	{
		error(_error_silent, "co-op: reflection tint %.2f %.2f %.2f %.2f to the clients", tint.alpha, tint.red,
			tint.green, tint.blue);
	}
	sent = tint;
	sent_any = TRUE;
}

/* host, every refresh: the animations the scripts play on scenery, at their
frames (_coop_event_scenery_animation_resync), MAXIMUM_ANIMATION_RESYNCS at
most. A client makes a script's named scenery a moment after the host does
(the object names, network_coop_handle_object_names), and one that joined
since had none of it: either missed the animation's start, and a scenery
animation is the scenery's whole movement (a cutscene's prop, flown or
walked through its shot) */
static void host_resync_scenery_animations(
	void)
{
	struct object_iterator iterator;
	struct scenery_datum *scenery;
	short count = 0;

	if (!host_resend.refresh)
		return;
	object_iterator_new(&iterator, _object_mask_scenery, 0);
	while (count < MAXIMUM_ANIMATION_RESYNCS &&
		(scenery = (struct scenery_datum *)object_iterator_next(&iterator)) != NULL)
	{
		struct distributed_coop_event *event;

		/* (bit 0: playing a script's animation, scenery.c) */
		if (!TEST_FLAG(scenery->flags, 0) || scenery->object.object.animation.animation_graph_index == NONE)
			continue;
		event = event_new(_coop_event_scenery_animation_resync);
		if (!event)
			return;
		event->object_index = iterator.index;
		event->name_index = scenery->object.object.name_index;
		event->definition_index = scenery->object.definition_index;
		event->tag_index = scenery->object.object.animation.animation_graph_index;
		event->value = scenery->object.object.animation.state.index;
		event->frame = scenery->object.object.animation.state.frame_index;
		count++;
	}
}

/* host, every refresh: the custom animations its units (not players') play,
at their frames (_coop_event_unit_animation_resync), MAXIMUM_ANIMATION_RESYNCS
at most */
static void host_resync_unit_animations(
	void)
{
	struct object_iterator iterator;
	struct unit_datum *unit;
	short count = 0;

	if (!host_resend.refresh)
		return;
	object_iterator_new(&iterator, _object_mask_unit, 0);
	while (count < MAXIMUM_ANIMATION_RESYNCS && (unit = (struct unit_datum *)object_iterator_next(&iterator)) != NULL)
	{
		struct distributed_coop_event *event;

		if (unit->unit.animation.state != _unit_state_user_animation || unit->unit.player_index != NONE ||
			unit->object.animation.animation_graph_index == NONE)
		{
			continue;
		}
		event = event_new(_coop_event_unit_animation_resync);
		if (!event)
			return;
		event->object_index = iterator.index;
		event->tag_index = unit->object.animation.animation_graph_index;
		event->value = unit->object.animation.state.index;
		event->frame = unit->object.animation.state.frame_index;
		count++;
	}
}

/* host: how the object looks now */
static void host_object_look(
	long object_index,
	struct object_datum *object,
	struct distributed_coop_object_look *look)
{
	struct unit_datum *unit = TEST_FLAG(_object_mask_unit, object->object.type) ? (struct unit_datum *)object : NULL;

	csmemset(look, 0, sizeof(*look));
	look->name_index = object->object.name_index;
	look->pad = (short)(host_unit_hatches(object_index) | host_unit_powered(object_index));
	look->object_index = object_index;
	look->definition_index = object->definition_index;
	csmemcpy(look->region_permutations, object->object.region_permutations, sizeof(look->region_permutations));
	look->scale = object->object.scale;
	if (look->pad & UNIT_LOOK_POWERED)
	{
		short function;

		for (function = 0; function < NUMBER_OF_INCOMING_OBJECT_FUNCTIONS; function++)
		{
			look->function_values[function] =
				(byte)(PIN(object->object.incoming_function_values[function], 0.0f, 1.0f) * 255.0f + 0.5f);
		}
	}
	look->vehicle_index = NONE;
	look->seat_index = NONE;
	look->emotion_animation_index = NONE;
	look->emotion_index = NONE;
	look->magic_seat_index = NONE;
	look->animation_index = NONE;
	/* (a biped: a vehicle's look is its hatches and power) */
	if (!unit || unit->object.type != _object_type_biped || unit->unit.player_index != NONE ||
		unit->unit.actor_index != NONE)
	{
		return;
	}
	look->pad |= UNIT_LOOK_CHARACTER;
	if (TEST_FLAG(unit->unit.flags, _unit_cannot_blink_bit))
		look->pad |= UNIT_LOOK_CANNOT_BLINK;
	if (TEST_FLAG(unit->unit.flags, _unit_aim_without_turning_bit))
		look->pad |= UNIT_LOOK_AIM_WITHOUT_TURNING;
	look->emotion_index = unit->unit.animation.emotion_index;
	look->emotion_animation_index = unit->unit.override_emotion_animation_index;
	look->magic_seat_index = unit->unit.magic_seat_index;
	if (unit->unit.animation.state != _unit_state_user_animation)
		look->animation_index = unit->object.animation.state.index;
	if (unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE)
	{
		look->vehicle_index = unit->object.parent_object_index;
		look->seat_index = unit->unit.parent_seat_index;
	}
}

/* host, each tick: the objects whose looks changed (and, every
OBJECT_REFRESH_TICKS, all whose looks ever have) */
static void host_send_object_looks(
	void)
{
	struct distributed_coop_object_looks_message message;
	struct object_iterator iterator;
	struct object_datum *object;
	short count = 0;

	object_iterator_new(&iterator, _object_mask_all, 0);
	while ((object = object_iterator_next(&iterator)) != NULL)
	{
		short absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.index);
		struct distributed_coop_object_look now;
		boolean changing;

		if (absolute_index < 0 || absolute_index >= MAXIMUM_OBJECTS_PER_MAP)
			continue;
		host_object_look(iterator.index, object, &now);
		if (host_sent_looks[absolute_index].object_index != iterator.index)
		{
			/* an object seen for the first time looks the same on every machine
			(but for what the flags say: a vehicle's hatches, a character's
			seat and face; every refresh sends them) */
			host_sent_looks[absolute_index].object_index = iterator.index;
			host_sent_looks[absolute_index].changed = FALSE;
			host_sent_looks[absolute_index].look = now;
			host_sent_looks[absolute_index].look.pad = 0;
			if (now.pad == 0)
				continue;
		}
		changing = csmemcmp(&host_sent_looks[absolute_index].look, &now, sizeof(now)) != 0;
		if (!changing && !(host_resend.refresh && host_sent_looks[absolute_index].changed))
			continue;
		if ((host_sent_looks[absolute_index].look.pad & UNIT_LOOK_TRACED) != (now.pad & UNIT_LOOK_TRACED))
		{
			error(_error_silent, "co-op hatches (host): %s %ld now %d (1 open, 2 closed, 3 neither)%s%s",
				coop_trace_tag(iterator.index), iterator.index, now.pad & UNIT_LOOK_HATCHES_MASK,
				(now.pad & UNIT_LOOK_POWERED) ? ", powered (actively controlled)" : "",
				(now.pad & UNIT_LOOK_SUSPENDED) ? ", suspended" : "");
		}
		if ((now.pad & UNIT_LOOK_CHARACTER) && (host_sent_looks[absolute_index].look.vehicle_index != now.vehicle_index ||
			host_sent_looks[absolute_index].look.seat_index != now.seat_index ||
			host_sent_looks[absolute_index].look.magic_seat_index != now.magic_seat_index))
		{
			error(_error_silent, "co-op character (host): %s %ld in %s seat %d, stance %d",
				coop_trace_tag(iterator.index), iterator.index, coop_trace_tag(now.vehicle_index), now.seat_index,
				now.magic_seat_index);
		}
		host_sent_looks[absolute_index].changed = TRUE;
		host_sent_looks[absolute_index].look = now;
		message.looks[count++] = now;
		if (count == MAXIMUM_OBJECT_LOOKS_PER_MESSAGE)
		{
			send_to_clients(&message, _distributed_message_coop_object_looks, count, sizeof(message.looks[0]));
			count = 0;
		}
	}
	if (count > 0)
		send_to_clients(&message, _distributed_message_coop_object_looks, count, sizeof(message.looks[0]));
}

/* ---------- the cinematic screen effect

The scripts' full-screen effects (cinematic_screen_effect_*: blur, warp,
light enhancement, desaturation, the video effect) are state the host's
scripts set and a client's never do. The host sends it when it changes and
every OBJECT_REFRESH_TICKS, for a client that joined since or missed it. */

struct distributed_coop_screen_effect_message
{
	struct distributed_message_header header;
	struct rasterizer_screen_effect_port_state state;
};

/* host: the state last sent */
static struct rasterizer_screen_effect_port_state host_sent_screen_effect;

static void host_send_screen_effect(
	void)
{
	struct distributed_coop_screen_effect_message message;

	rasterizer_screen_effect_port_get(&message.state);
	if (!host_resend.refresh && !csmemcmp(&message.state, &host_sent_screen_effect, sizeof(message.state)))
		return;
	host_sent_screen_effect = message.state;
	send_to_clients(&message, _distributed_message_coop_screen_effect, 1, sizeof(message.state));
}

word network_coop_screen_effect_entry_size(
	void)
{
	return sizeof(struct rasterizer_screen_effect_port_state);
}

void network_coop_handle_screen_effect(
	void const *entries,
	short count)
{
	struct rasterizer_screen_effect_port_state state;
	/* every field from the tint onward is a real (rasterizer_cinematics.h) */
	real const *reals = &state.filter_desaturation_tint.red;
	short real_count = (short)((sizeof(state) -
		offsetof(struct rasterizer_screen_effect_port_state, filter_desaturation_tint)) / sizeof(real));
	short index;

	if (!coop_client() || count != 1)
		return;
	csmemcpy(&state, entries, sizeof(state));
	for (index = 0; index < real_count; index++)
	{
		if (!distributed_real_valid(reals[index]))
			return;
	}
	/* (what the rasterizer can draw: its convolution types and overbright
	modes, a script's few extra passes, and video with no convolution, as
	rasterizer_screen_effect_set_video leaves it) */
	state.convolution_type = (short)PIN(state.convolution_type, 0, SCREEN_EFFECT_CONVOLUTION_TYPES - 1);
	state.convolution_extra_passes = (short)PIN(state.convolution_extra_passes, 0, SCREEN_EFFECT_MAXIMUM_EXTRA_PASSES);
	state.video_overbright_mode = (short)PIN(state.video_overbright_mode, 0, SCREEN_EFFECT_OVERBRIGHT_MODES - 1);
	if (state.video_on)
	{
		state.convolution_type = 0;
		state.convolution_extra_passes = 0;
		state.convolution_radius[0] = state.convolution_radius[1] = 0.0f;
	}
	/* the game can only blur one window, so split screen goes without */
	if (main_get_window_count() > 1)
	{
		state.convolution_type = 0;
		state.convolution_radius[0] = state.convolution_radius[1] = 0.0f;
	}
	rasterizer_screen_effect_port_set(&state);
}

/* host: what its scripts have attached, sent again every
OBJECT_REFRESH_TICKS for a client that joined since */
enum
{
	MAXIMUM_ATTACHMENTS = 32,
};

static struct
{
	long parent_index;
	long child_index;
	short parent_marker_index;
	short child_marker_index;
} host_attachments[MAXIMUM_ATTACHMENTS];
static short host_attachment_count;

/* host: the HUD state the scripts set that a late joiner would lack: the
objective, and the nav points active (their kind, nav index, target, marker
and offset as the note was given), resent by host_send_hud_state */
enum
{
	MAXIMUM_NAV_POINTS = 16,
};

static struct
{
	short objective;
	short nav_point_count;
	struct
	{
		short kind;
		short nav_index;
		long target;
		long marker;
		real vertical_offset;
	} nav_points[MAXIMUM_NAV_POINTS];
} host_hud_state;

/* host: the looping sounds the scripts have started (music, ambience).
They are resent every OBJECT_REFRESH_TICKS so a late joiner hears them.
One that plays once (a cutscene's music or dialogue: a fake impulse one)
ends when the sound system has played it, which a host that draws nothing
(a dedicated server: debug_no_drawing) never does: there it is ended once
it has had the time to play (length, the most its sounds can take, and
LOOPING_SOUND_END_MARGIN_TICKS), as the scripts' stop would end it, and is
not resent in that margin's time before then, when a client's copy may
have ended and a client of an earlier build would start it again. */
enum
{
	MAXIMUM_LOOPING_SOUNDS = 32,
	LOOPING_SOUND_STOP_INTERVAL_TICKS = TICKS_PER_SECOND / 2,
	LOOPING_SOUND_STOP_RETRIES = 3,
	LOOPING_SOUND_END_MARGIN_TICKS = 2 * TICKS_PER_SECOND,
	/* (a sound's time, its linked permutations together, taken as an hour at most) */
	MAXIMUM_LOOPING_SOUND_PART_MILLISECONDS = 60 * 60 * 1000,
};

static struct
{
	long definition_index;
	long object_index;
	real scale;
	long start_time;
	/* (ticks; 0: it is never ended here) */
	long length;
} host_looping_sounds[MAXIMUM_LOOPING_SOUNDS];
static short host_looping_sound_count;

/* A burst of lost packets can take all the consecutive copies of a stop.
Send it again as a new event, unless the scripts start the sound again. */
static struct
{
	long definition_index;
	short ticks;
	short retries;
} host_looping_sound_stops[MAXIMUM_LOOPING_SOUNDS];
static short host_looping_sound_stop_count;

/* client: the looping sounds that play once (a cutscene's music or
dialogue: fake impulse ones) the host's events started here. One that is no
longer playing here has played out, but the host's copy can play on longer
(a dedicated server, which renders no sound, never finishes it), and its
resends would start it again from the beginning, over and over. The host's
stop forgets it, so the scripts can start it again. */
static struct
{
	long definition_indices[MAXIMUM_LOOPING_SOUNDS];
	short count;
} client_looping_sounds;

/* host, each tick: which of the scenario's named objects there are, every
OBJECT_NAMES_INTERVAL_TICKS, and (port) at once when that changes and the
tick after: a client makes or deletes one when two messages running say so,
and a cutscene's props the scripts made (the hangar marine's batons in a10)
came half a second to a second late, at the next two */
static void host_send_object_names(
	void)
{
	static struct distributed_coop_object_names sent;
	static long changed_time = NONE;
	struct distributed_coop_object_names_message message;
	struct distributed_coop_object_names *names = &message.names;
	short name_index;
	long now = game_time_get();

	/* Expanded MCC maps carry all names in their dedicated messages. */
	if (mcc_object_names_active()) return;
	csmemset(names, 0, sizeof(*names));
	names->structure_bsp_index = global_structure_bsp_index_get();
	names->name_count = (short)MIN(global_scenario_get()->object_names.count, MAXIMUM_OBJECT_NAMES_PER_SCENARIO);
	for (name_index = 0; name_index < names->name_count; name_index++)
	{
		if (object_index_from_name_index(name_index) != NONE)
			names->present[name_index / 8] |= (byte)(1 << (name_index % 8));
	}
	if (csmemcmp(names, &sent, sizeof(sent)) != 0)
	{
		sent = *names;
		changed_time = now;
	}
	/* (a new map's clock starts again: a change before it is none) */
	if (changed_time != NONE && changed_time > now)
		changed_time = NONE;
	if (!host_resend.joined && now % OBJECT_NAMES_INTERVAL_TICKS != 0 &&
		(changed_time == NONE || now - changed_time > 1))
	{
		return;
	}
	send_to_clients(&message, _distributed_message_coop_object_names, 1, sizeof(message.names));
}

static void skip_vote_clear(
	void)
{
	short index;

	skip_vote.voted = FALSE;
	skip_vote.votes = 0;
	for (index = 0; index < NUMBEROF(skip_vote.client_vote_times); index++)
	{
		skip_vote.client_heard_times[index] = NONE;
		skip_vote.client_vote_times[index] = NONE;
	}
}

/* host: skips the cinematic when its player pressed the skip key while a
skip is offered (the clients have no say) */
static void host_count_skip_votes(
	void)
{
	long now = game_time_get();
	boolean skippable = cinematic_in_progress() && cinematic_can_be_skipped();
	boolean was_offered = skip_vote.offered;

	/* Wait until the save the script makes when the cutscene becomes
	skippable has been written; reverting earlier would go back to the save
	before it. A save requested later in the cutscene doesn't hold up the
	skip, since the skip cancels it, as in a solo game. */
	if (!skippable)
		skip_vote.skip_save_written = FALSE;
	else if (!main_saving_map())
		skip_vote.skip_save_written = TRUE;
	skip_vote.offered = skippable && skip_vote.skip_save_written && now >= skip_vote.cooldown_until;
	if (skip_vote.offered && !was_offered)
		error(_error_silent, "co-op: the cutscene can be skipped (by the host)");
	if (!skip_vote.offered)
	{
		skip_vote_clear();
		skip_vote.voters = 0;
		skip_vote.requested = FALSE;
		return;
	}
	/* already requested: main.c skips at the end of this frame */
	if (skip_vote.requested)
		return;
	skip_vote.voters = 1;
	skip_vote.votes = skip_vote.voted ? 1 : 0;
	if (skip_vote.voted)
	{
		error(_error_silent, "co-op: the host skips the cutscene");
		skip_vote.requested = TRUE;
		main_skip_cinematic();
	}
}

/* the least speed (squared, world units a tick) of an object the cutscene
camera films when the scripts don't name it */
#define CAMERA_OBJECT_SPEED 0.01f
/* the camera an observer accepts (observer.c) */
#define CAMERA_WORLD_BOUND 5000.0f
#define CAMERA_MINIMUM_FIELD_OF_VIEW 0.001f
#define CAMERA_MAXIMUM_FIELD_OF_VIEW (_pi / 2.0f)

/* Host: the object the cutscene camera films: the nearest vehicle moving
close to it, the camera moving with it (a camera riding along with a drop
pod or a Pelican), else the one the scripts set it relative to; NONE for a
camera on its own. The last one is kept while it stays close and the camera
keeps moving with it, so the camera doesn't jump between two. (port: with
it: a still camera by a vehicle rocking at rest, a Warthog in a10's hangar
by Sgt Johnson's close-ups, was placed on a client by the Warthog, and shook
with it) */
static boolean camera_moves_with(
	real_vector3d const *camera_velocity,
	struct object_datum const *object)
{
	real_vector3d difference;
	real speed_squared = magnitude_squared3d(&object->object.translational_velocity);

	if (speed_squared <= CAMERA_OBJECT_SPEED)
		return FALSE;
	vector_from_points3d((real_point3d const *)camera_velocity,
		(real_point3d const *)&object->object.translational_velocity, &difference);
	/* (within a quarter of the vehicle's speed) */
	return magnitude_squared3d(&difference) < speed_squared / 16.0f;
}

static long camera_object_get(
	struct observer_result const *camera)
{
	static long filmed = NONE;
	static real_point3d last_position;
	static long last_time = NONE;
	real nearest = CAMERA_OBJECT_DISTANCE * CAMERA_OBJECT_DISTANCE;
	real_vector3d camera_velocity = *global_zero_vector3d;
	struct object_iterator iterator;
	struct object_datum *object;

	/* (how far the camera moved since the last tick: a world unit a tick,
	as an object's velocity is) */
	if (last_time == game_time_get() - 1)
		vector_from_points3d(&last_position, &camera->position, &camera_velocity);
	last_position = camera->position;
	last_time = game_time_get();
	object = object_try_and_get_and_verify_type(filmed, _object_mask_vehicle);
	if (object && distance_squared3d(&camera->position, &object->object.position) < nearest &&
		camera_moves_with(&camera_velocity, object))
	{
		return filmed;
	}
	filmed = NONE;
	object_iterator_new(&iterator, _object_mask_vehicle, 0);
	while ((object = object_iterator_next(&iterator)) != NULL)
	{
		real distance = distance_squared3d(&camera->position, &object->object.position);

		if (distance < nearest && object->object.parent_object_index == NONE &&
			camera_moves_with(&camera_velocity, object))
		{
			nearest = distance;
			filmed = iterator.index;
		}
	}
	if (filmed != NONE)
		return filmed;
	return object_try_and_get(scripted_camera_object_relative_to()) ? scripted_camera_object_relative_to() : NONE;
}

/* (trace, in debug.txt: an object's tag, short) */
static char const *coop_trace_tag(
	long object_index)
{
	struct object_datum *object = object_index != NONE ? object_try_and_get(object_index) : NULL;
	char const *name;
	char const *last;

	if (!object)
		return "none";
	name = tag_get_name(object->definition_index);
	last = strrchr(name, '\\');
	return last ? last + 1 : name;
}

/* (trace) a tag's name's last part, "none" for none */
static char const *coop_trace_tag_name(
	long tag_index)
{
	char const *name;
	char const *last;

	if (tag_index == NONE)
		return "none";
	name = tag_get_name(tag_index);
	last = strrchr(name, '\\');
	return last ? last + 1 : name;
}

/* (trace) an object's scenario name, "unnamed" for none */
static char const *coop_trace_object_name(
	long object_index)
{
	struct object_datum *object = object_index != NONE ? object_try_and_get(object_index) : NULL;
	struct scenario *scenario = global_scenario_get();

	if (!object || object->object.name_index < 0 || object->object.name_index >= scenario->object_names.count)
		return "unnamed";
	return TAG_BLOCK_GET_ELEMENT(&scenario->object_names, object->object.name_index, struct scenario_object_name)->name;
}

/* (trace: where this machine's first player sits, as "vehicle seat N" or
"on foot") */
static void coop_trace_seat(
	char *text,
	long size)
{
	long player_index = local_player_get_player_index(0);
	struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	struct unit_datum *unit = player ? (struct unit_datum *)object_try_and_get_and_verify_type(player->unit_index,
		_object_mask_unit) : NULL;

	if (!unit)
		snprintf(text, (size_t)size, "no unit");
	else if (unit->object.parent_object_index == NONE)
		snprintf(text, (size_t)size, "on foot");
	else
	{
		snprintf(text, (size_t)size, "%s seat %d", coop_trace_tag(unit->object.parent_object_index),
			unit->unit.parent_seat_index);
	}
}

/* host: the unit whose own eyes its camera is: its player's first person,
or the scripts' first-person camera (camera_set_first_person); else NONE */
static long host_camera_eyes_unit(
	void)
{
	switch (director_get_perspective(0))
	{
	case _director_perspective_scripted:
	{
		long unit_index = scripted_camera_object_relative_to();

		return unit_index != NONE && scripted_camera_object_is_first_person_camera(unit_index) &&
			unit_try_and_get(unit_index) ? unit_index : NONE;
	}
	case _director_perspective_first_person:
	{
		long player_index = local_player_get_player_index(0);
		struct player_datum *player = player_index != NONE ? player_try_and_get(player_index) : NULL;

		return player && unit_try_and_get(player->unit_index) ? player->unit_index : NONE;
	}
	default:
		return NONE;
	}
}

/* host: the presentation sent to every client this tick */
static void host_presentation(
	struct distributed_coop_presentation *presentation)
{
	struct observer_result const *camera = observer_get_camera(0);
	struct hud_timer_state timer;
	real_rgb_color fade_color;
	boolean fading_out;
	long elapsed;
	long eyes_unit_index = NONE;

	csmemset(presentation, 0, sizeof(*presentation));
	SET_FLAG(presentation->flags, _presentation_cinematic_bit, cinematic_in_progress());
	SET_FLAG(presentation->flags, _presentation_letterbox_bit, cinematic_globals->show_letterbox);
	player_effect_port_screen_fade_get(&fade_color, &presentation->fade_ticks, &fading_out,
		&presentation->fade_start_time);
	SET_FLAG(presentation->flags, _presentation_fading_out_bit, fading_out);
	presentation->fade_color[0] = (byte)(PIN(fade_color.red, 0.0f, 1.0f) * 255.0f + 0.5f);
	presentation->fade_color[1] = (byte)(PIN(fade_color.green, 0.0f, 1.0f) * 255.0f + 0.5f);
	presentation->fade_color[2] = (byte)(PIN(fade_color.blue, 0.0f, 1.0f) * 255.0f + 0.5f);
	elapsed = game_time_get() - presentation->fade_start_time;
	presentation->fade_elapsed = (short)PIN(elapsed, 0, SHORT_MAX);
	if (camera)
	{
		presentation->camera_position = camera->position;
		distributed_vector_pack(&camera->forward, DISTRIBUTED_UNIT_SCALE, &presentation->camera_forward);
		distributed_vector_pack(&camera->up, DISTRIBUTED_UNIT_SCALE, &presentation->camera_up);
		presentation->camera_field_of_view =
			(word)PIN(camera->field_of_view * FIELD_OF_VIEW_SCALE + 0.5f, 1, UNSIGNED_SHORT_MAX);
		presentation->camera_object_index = camera_object_get(camera);
		/* (port: a unit's own eyes, which a client looks through on its copy:
		PRESENTATION_EYES_BIT. A filmed vehicle and an offset from it, two
		ticks apart on a client, put the view somewhere else in a tumbling
		lifepod) */
		eyes_unit_index = host_camera_eyes_unit();
		if (eyes_unit_index != NONE)
			presentation->camera_object_index = eyes_unit_index;
		if (presentation->camera_object_index != NONE)
		{
			vector_from_points3d(&object_get(presentation->camera_object_index)->object.position, &camera->position,
				&presentation->camera_object_offset);
		}
	}
	else
		presentation->camera_object_index = NONE;

	presentation->camera_scripted = (byte)(*director_camera_scripted != FALSE);
	presentation->input_disabled = (byte)!player_input_enabled();
	presentation->scripted_shake = (byte)player_effect_port_scripted_active();
	presentation->players_vitality_set = (byte)players_vitality.set;
	presentation->activating_cluster = (short)(objects_get_activating_cluster_index() + 1);
	presentation->players_maximum_body_vitality = players_vitality.maximum_body;
	presentation->players_maximum_shield_vitality = players_vitality.maximum_shield;
	game_allegiance_get_teams(presentation->ally_teams, presentation->friendly_teams);
	SET_FLAG(presentation->flags, _presentation_skippable_bit, skip_vote.offered);
	presentation->skip_votes = (byte)(MIN(skip_vote.votes, PRESENTATION_SKIP_VOTES_MASK) |
		(eyes_unit_index != NONE ? PRESENTATION_EYES_BIT : 0));
	/* (trace: what a client is told of the host's view, as it changes) */
	{
		static long traced[7] = { -1, -1, -1, -1, -1, -1, -1 };
		long now[7];
		char seat[96];

		now[0] = TEST_FLAG(presentation->flags, _presentation_cinematic_bit);
		now[1] = presentation->camera_scripted;
		now[2] = presentation->input_disabled;
		now[3] = !player_control_port_camera_control_enabled();
		now[4] = director_get_perspective(0);
		now[5] = eyes_unit_index;
		now[6] = presentation->camera_object_index;
		if (csmemcmp(traced, now, sizeof(now)))
		{
			csmemcpy(traced, now, sizeof(now));
			coop_trace_seat(seat, sizeof(seat));
			error(_error_silent, "co-op view (host): cinematic %ld scripted %ld input off %ld camera locked %ld "
				"perspective %ld eyes %s camera object %s; player 0 %s",
				now[0], now[1], now[2], now[3], now[4], coop_trace_tag(now[5]), coop_trace_tag(now[6]), seat);
		}
	}
	presentation->skip_voters = (byte)(MIN(skip_vote.voters, PRESENTATION_SKIP_VOTERS_MASK) |
		(PIN(players_get_respawn_failure(), 0, NUMBER_OF_RESPAWN_FAILURES - 1) << PRESENTATION_RESPAWN_FAILURE_SHIFT) |
		(player_control_port_camera_control_enabled() ? 0 : PRESENTATION_CAMERA_LOCKED_BIT));

	SET_FLAG(presentation->flags, _presentation_show_hud_bit, hud_scripted_globals->show_hud);
	SET_FLAG(presentation->flags, _presentation_show_help_text_bit, hud_scripted_globals->show_hud_help_text);
	presentation->unit_hud_flags = hud_unit_port_script_flags();
	presentation->weapon_hud_flags = hud_weapon_port_script_flags();
	hud_messaging_port_timer_get(&timer);
	SET_FLAG(presentation->flags, _presentation_timer_paused_bit, timer.paused);
	SET_FLAG(presentation->flags, _presentation_timer_enabled_bit, timer.enabled);
	presentation->timer_reference_time = timer.reference_time;
	presentation->timer_ticks = timer.ticks;
	presentation->timer_flash_cutoff = timer.flash_cutoff;
	presentation->timer_x = timer.x;
	presentation->timer_y = timer.y;
	presentation->timer_corner = timer.corner;
}

static void client_cinematic_end(
	void)
{
	if (!coop_presentation.cinematic_started)
		return;
	coop_presentation.cinematic_started = FALSE;
	cinematic_stop();
}

/* client with nothing else to watch: moves the camera (position, forward,
up) behind and above the host's eyes, like spectating a teammate. It eases
toward the target so the host looking around doesn't jerk it. Returns
whether the result is a camera the observer can accept. */
static boolean client_watch_host_from_behind(
	real_point3d *position,
	real_vector3d *forward,
	real_vector3d *up)
{
	real_point3d behind;
	real_vector3d level = { forward->i, forward->j, 0.0f };

	if (normalize3d(&level) == 0.0f)
		level = *forward;
	point_from_line3d(position, &level, -WATCH_HOST_DISTANCE, &behind);
	behind.z += WATCH_HOST_HEIGHT;
	if (!coop_presentation.watching_host_valid)
	{
		coop_presentation.watching_host_valid = TRUE;
		coop_presentation.watching_host_position = behind;
		coop_presentation.watching_host_forward = *forward;
	}
	else
	{
		points_interpolate(&coop_presentation.watching_host_position, &behind, WATCH_HOST_FOLLOW,
			&coop_presentation.watching_host_position);
		vectors_interpolate(&coop_presentation.watching_host_forward, forward, WATCH_HOST_FOLLOW,
			&coop_presentation.watching_host_forward);
	}
	if (normalize3d(&coop_presentation.watching_host_forward) == 0.0f)
		return FALSE;
	*position = coop_presentation.watching_host_position;
	*forward = coop_presentation.watching_host_forward;
	/* World up is not square to a host looking up or down. Rebuild up from
	   the look direction when that pair would fail the camera check. */
	up->i = 0.0f;
	up->j = 0.0f;
	up->k = 1.0f;
	if (!distributed_axes_make_valid(forward, up))
		observer_up_from_forward(forward, up);
	return valid_real_vector3d_axes2(forward, up);
}

/* client: looks through the host's camera, or with its own */
static void client_host_camera_set(
	boolean host_camera)
{
	if (coop_presentation.host_camera == host_camera)
		return;
	coop_presentation.host_camera = host_camera;
	director_script_camera(host_camera);
}

static void client_apply_hud(
	struct distributed_coop_event const *event)
{
	switch (event->type)
	{
	case _coop_hud_help_text:
		hud_scripted_globals->show_hud_help_text = event->frame != 0;
		if (event->value >= 0 && event->value < hud_messaging_port_message_count())
			scripted_hud_set_state_message(event->value);
		break;
	case _coop_hud_objective:
		if (event->value >= 0 && event->value < hud_messaging_port_message_count())
			scripted_hud_set_objective(event->value);
		break;
	case _coop_hud_help_flash:
		scripted_hud_set_flashing_state(event->value != 0);
		break;
	case _coop_hud_messages_clear:
		scripted_hud_messages_clear();
		break;
	case _coop_hud_checkpoint:
		hud_autosave(event->value != 0);
		break;
	default:
		break;
	}
}

static void client_apply_player_effect(
	struct distributed_coop_event const *event)
{
	real const *reals = event->reals;

	switch (event->type)
	{
	case _coop_player_effect_translation:
		/* (the camera's shake, which moves it no further than an observer
		accepts) */
		scripted_player_effect_set_translation(PIN(reals[0], -CAMERA_WORLD_BOUND, CAMERA_WORLD_BOUND),
			PIN(reals[1], -CAMERA_WORLD_BOUND, CAMERA_WORLD_BOUND), PIN(reals[2], -CAMERA_WORLD_BOUND, CAMERA_WORLD_BOUND));
		break;
	case _coop_player_effect_rotation:
		scripted_player_effect_set_rotation(reals[0], reals[1], reals[2]);
		break;
	case _coop_player_effect_start:
		scripted_player_effect_start(PIN(reals[0], 0.0f, 1.0f), PIN(reals[1], 0.0f, 60.0f));
		break;
	case _coop_player_effect_stop:
		scripted_player_effect_stop(PIN(reals[0], 0.0f, 60.0f));
		break;
	default:
		break;
	}
}

static void client_apply_nav_point(
	struct distributed_coop_event const *event)
{
	struct scenario *scenario = global_scenario_get();
	boolean activate = event->value != NONE;
	boolean flag = event->type == _coop_nav_point_team_flag || event->type == _coop_nav_point_unit_flag;
	boolean team = event->type == _coop_nav_point_team_flag || event->type == _coop_nav_point_team_object;
	real offset = event->reals[0];

	if (activate && (event->value < 0 || event->value >= hud_globals->waypoint.arrows.count))
		return;
	if (flag && (event->object_index < 0 || event->object_index >= scenario->cutscene_flags.count))
		return;
	if (team && (event->target < 0 || event->target >= NUMBER_OF_SOLO_CAMPAIGN_TEAMS))
		return;
	if (!team && !object_try_and_get_and_verify_type(event->target, _object_mask_unit))
		return;
	switch (event->type)
	{
	case _coop_nav_point_team_flag:
		if (activate)
			hud_activate_team_nav_point_with_flag(event->value, (short)event->target, (short)event->object_index, offset);
		else
			hud_deactivate_team_nav_point_with_flag((short)event->target, (short)event->object_index);
		break;
	case _coop_nav_point_team_object:
		if (activate)
			hud_activate_team_nav_point_with_object(event->value, (short)event->target, event->object_index, offset);
		else
			hud_deactivate_team_nav_point_with_object((short)event->target, event->object_index);
		break;
	case _coop_nav_point_unit_flag:
		if (activate)
			hud_unit_activate_nav_point_with_flag(event->value, event->target, (short)event->object_index, offset);
		else
			hud_unit_deactivate_nav_point_with_flag(event->target, (short)event->object_index);
		break;
	case _coop_nav_point_unit_object:
		if (activate)
			hud_unit_activate_nav_point_with_object(event->value, event->target, event->object_index, offset);
		else
			hud_unit_deactivate_nav_point_with_object(event->target, event->object_index);
		break;
	default:
		break;
	}
}

/* The host's scripts (and AI) start an animation before its objects update
in the same tick, which steps it a frame on; the event carries the frame it
began at, and the states of that tick the stepped one. A client starts it
here on that tick after its own objects' update, so a frame on, or every
cutscene animation ran a frame behind the host's for its length. (A
resync's frame is the host's after its update already.) */
#define EVENT_ANIMATION_FRAMES_STEPPED 1

static byte held_event_kind(byte kind);
/* (rasterizer_xbox_models.c: the scripts' tint of the models' reflections) */
void rasterizer_model_ambient_reflection_tint(real alpha, real red, real green, real blue);

/* FALSE without the unit here yet (client_hold_event); frames_since past
the event's frame */
static boolean client_start_unit_animation(
	struct distributed_coop_event const *event,
	long frames_since)
{
	struct animation *animation;
	long frame;

	if (!distributed_object_index_valid(event->object_index) || !network_objects_client_has(event->object_index) ||
		!object_try_and_get_and_verify_type(event->object_index, _object_mask_unit))
	{
		return FALSE;
	}
	if (event->tag_index == NONE)
	{
		unit_stop_custom_animation(event->object_index);
		return TRUE;
	}
	animation = distributed_graph_animation(event->tag_index, event->value);
	if (!animation)
		return TRUE;
	frame = event->frame + frames_since +
		(held_event_kind(event->kind) == event->kind ? EVENT_ANIMATION_FRAMES_STEPPED : 0);
	if (frame >= animation->frame_count)
		frame = animation->frame_count - 1;
	if (frames_since)
	{
		error(_error_silent, "co-op: %s %ld plays the host's custom animation %d late (made since), at frame %ld",
			coop_trace_tag(event->object_index), event->object_index, event->value, frame);
	}
	unit_port_play_user_animation(event->object_index, event->tag_index, event->value,
		frames_since ? FALSE : event->interpolate, (short)frame);
	return TRUE;
}

static void client_hold_event(struct distributed_coop_event const *event);

static void client_apply_unit_animation(
	struct distributed_coop_event const *event)
{
	if (!client_start_unit_animation(event, 0))
		client_hold_event(event);
}

/* client: the custom animation the host's unit plays, if its copy is not
playing it already (_coop_event_unit_animation_resync) */
static void client_apply_unit_animation_resync(
	struct distributed_coop_event const *event)
{
	struct unit_datum *unit;

	if (!distributed_object_index_valid(event->object_index) || !network_objects_client_has(event->object_index) ||
		!(unit = (struct unit_datum *)object_try_and_get_and_verify_type(event->object_index, _object_mask_unit)))
	{
		client_hold_event(event);
		return;
	}
	if (unit->unit.player_index != NONE)
		return;
	if (unit->unit.animation.state == _unit_state_user_animation &&
		unit->object.animation.animation_graph_index == event->tag_index &&
		unit->object.animation.state.index == event->value)
	{
		return;
	}
	if (distributed_graph_animation(event->tag_index, event->value))
	{
		error(_error_silent, "co-op: %s %ld plays the host's custom animation %d again, at frame %d (here state %d)",
			coop_trace_tag(event->object_index), event->object_index, event->value, event->frame,
			unit->unit.animation.state);
		unit_port_play_user_animation(event->object_index, event->tag_index, event->value, FALSE, event->frame);
	}
}

/* client: events about objects this machine has not made yet (the
scripts made them this tick: a unit or item's copy follows a moment after
in the object stream, a scenery's after the object names): a unit's or a
scenery's animation, at the frame the host's has reached by then, and an
attach. Played as soon as their objects are here, for a few seconds; the
host's refreshes resend what was missed past that. */
/* client: the function inputs of the vehicles the host's scripts fly
(client_set_function_values) */
#define MAXIMUM_HOST_FUNCTION_VALUES 16

static struct
{
	long object_indices[MAXIMUM_HOST_FUNCTION_VALUES];
	byte values[MAXIMUM_HOST_FUNCTION_VALUES][NUMBER_OF_INCOMING_OBJECT_FUNCTIONS];
	short count;
} client_function_values;

#define MAXIMUM_HELD_EVENTS 32
#define HELD_EVENT_TICKS (5 * TICKS_PER_SECOND)

static struct
{
	struct distributed_coop_event events[MAXIMUM_HELD_EVENTS];
	long times[MAXIMUM_HELD_EVENTS];
	short count;
} client_held_events;

/* starts the host's scenery animation on this machine's copy, frames_since
past the event's frame; FALSE without the copy (or the animation). A
resync leaves a copy playing the animation already be. */
static boolean client_start_scenery_animation(
	struct distributed_coop_event const *event,
	long frames_since,
	boolean resync)
{
	long scenery_index = object_find(event->name_index, event->object_index, event->definition_index,
		_object_mask_scenery);
	struct animation *animation = distributed_graph_animation(event->tag_index, event->value);
	struct scenery_datum *scenery;
	long frame;

	if (scenery_index == NONE || !animation)
		return FALSE;
	scenery = scenery_get(scenery_index);
	if (resync && TEST_FLAG(scenery->flags, 0) &&
		scenery->object.object.animation.animation_graph_index == event->tag_index &&
		scenery->object.object.animation.state.index == event->value)
	{
		return TRUE;
	}
	frame = event->frame + frames_since +
		(resync || event->kind == _coop_event_scenery_animation_resync ? 0 : EVENT_ANIMATION_FRAMES_STEPPED);
	if (frame >= animation->frame_count)
		frame = animation->frame_count - 1;
	if (resync || frames_since)
	{
		error(_error_silent, "co-op: %s %ld plays the host's scenery animation %d %s, at frame %ld",
			coop_trace_tag(scenery_index), scenery_index, event->value, resync ? "again" : "late (made since)", frame);
	}
	/* scenery animations have no random permutations, so the name finds the same one */
	scenery_animation_start_at_frame(scenery_index, event->tag_index, animation->name, (short)frame);
	return TRUE;
}

/* the held event's kind, as one: a resync is its event's */
static byte held_event_kind(
	byte kind)
{
	return kind == _coop_event_scenery_animation_resync ? _coop_event_scenery_animation :
		kind == _coop_event_unit_animation_resync ? _coop_event_unit_animation : kind;
}

/* client: an event whose objects are not here yet, kept (the newest of a
kind for an object replaces its older: an animation, or an attach of the
same child) */
static void client_hold_event(
	struct distributed_coop_event const *event)
{
	short index;

	for (index = 0; index < client_held_events.count; index++)
	{
		struct distributed_coop_event const *held = &client_held_events.events[index];

		if (held_event_kind(held->kind) == held_event_kind(event->kind) && held->object_index == event->object_index &&
			(event->kind != _coop_event_attach || held->target == event->target))
		{
			break;
		}
		/* (an attach's child elsewhere: the older attach of it is gone) */
		if (event->kind == _coop_event_attach && held->kind == _coop_event_attach && held->target == event->target)
			break;
	}
	if (index == client_held_events.count)
	{
		if (client_held_events.count == MAXIMUM_HELD_EVENTS)
			return;
		client_held_events.count++;
	}
	client_held_events.events[index] = *event;
	client_held_events.times[index] = coop_presentation.played_time;
}

static boolean client_try_attach(struct distributed_coop_event const *event);

/* client: a vehicle's hatches opened or closed as the host's scripts did
(unit_open, unit_close), as far on as the host's are by now: a vehicle the
scripts close as they make it (The Maw's cinematic Banshee) had its canopy
open on a client, whose copy came after the close and missed it. FALSE
without the unit here yet. */
static boolean client_start_unit_open(
	struct distributed_coop_event const *event,
	long frames_since)
{
	struct unit_datum *unit;
	long graph_index;
	short animation_index;

	if (!distributed_object_index_valid(event->object_index) || !network_objects_client_has(event->object_index) ||
		!(unit = (struct unit_datum *)object_try_and_get_and_verify_type(event->object_index, _object_mask_unit)))
	{
		return FALSE;
	}
	if (event->value)
		unit_open(event->object_index);
	else
		unit_close(event->object_index);
	graph_index = unit->object.animation.animation_graph_index;
	animation_index = unit->object.animation.state.index;
	if ((unit->unit.animation.state == _unit_state_opening || unit->unit.animation.state == _unit_state_closing) &&
		graph_index != NONE && animation_index >= 0 &&
		animation_index < animation_graph_definition_get(graph_index)->animations.count)
	{
		short frame_count = TAG_BLOCK_GET_ELEMENT(&animation_graph_definition_get(graph_index)->animations,
			animation_index, struct animation)->frame_count;
		long frame = unit->object.animation.state.frame_index + frames_since + EVENT_ANIMATION_FRAMES_STEPPED;

		if (frames_since)
		{
			error(_error_silent, "co-op: %s %ld %s as the host's, late (made since), at frame %ld",
				coop_trace_tag(event->object_index), event->object_index, event->value ? "opened" : "closed",
				MIN(frame, frame_count - 1));
		}
		unit->object.animation.state.frame_index = (short)MAX(0, MIN(frame, frame_count - 1));
	}
	return TRUE;
}

/* client, each tick: the held events whose objects it has now */
static void client_play_held_events(
	void)
{
	short index;

	for (index = 0; index < client_held_events.count; index++)
	{
		struct distributed_coop_event const *event = &client_held_events.events[index];
		long since = coop_presentation.played_time - client_held_events.times[index];
		boolean done;

		if (since < 0 || since > HELD_EVENT_TICKS)
			done = TRUE;
		else if (held_event_kind(event->kind) == _coop_event_scenery_animation)
			done = client_start_scenery_animation(event, since, FALSE);
		else if (held_event_kind(event->kind) == _coop_event_unit_animation)
			done = client_start_unit_animation(event, since);
		else if (event->kind == _coop_event_attach)
			done = client_try_attach(event);
		else if (event->kind == _coop_event_unit_open)
			done = client_start_unit_open(event, since);
		else
			done = TRUE;
		if (done)
		{
			client_held_events.events[index] = client_held_events.events[--client_held_events.count];
			client_held_events.times[index] = client_held_events.times[client_held_events.count];
			index--;
		}
	}
}

static void client_apply_scenery_animation(
	struct distributed_coop_event const *event,
	boolean resync)
{
	if (!client_start_scenery_animation(event, 0, resync))
		client_hold_event(event);
}

/* index of the looping sound in client_looping_sounds, or NONE */
static short client_looping_sound_find(
	long definition_index)
{
	short index;

	for (index = 0; index < client_looping_sounds.count; index++)
	{
		if (client_looping_sounds.definition_indices[index] == definition_index)
			return index;
	}
	return NONE;
}

static void client_looping_sound_started(
	long definition_index)
{
	struct looping_sound_definition *definition = looping_sound_definition_get(definition_index);

	if (TEST_FLAG(definition->flags, _looping_sound_fake_impulse_sound_bit) &&
		definition->runtime_scripting_sound_index != NONE &&
		client_looping_sound_find(definition_index) == NONE &&
		client_looping_sounds.count < MAXIMUM_LOOPING_SOUNDS)
	{
		client_looping_sounds.definition_indices[client_looping_sounds.count++] = definition_index;
	}
}

static void client_looping_sound_forget(
	long definition_index)
{
	short index = client_looping_sound_find(definition_index);

	if (index != NONE)
		client_looping_sounds.definition_indices[index] = client_looping_sounds.definition_indices[--client_looping_sounds.count];
}

static void client_apply_sound(
	struct distributed_coop_event const *event)
{
	long object_index = event->object_index != NONE && network_objects_client_has(event->object_index) ?
		event->object_index : NONE;
	real scale = PIN(event->reals[0], 0.0f, 1.0f);

	switch (event->type)
	{
	case _coop_sound_impulse:
		if (distributed_tag_of_group(event->tag_index, SOUND_DEFINITION_TAG))
		{
			scripted_sound_new(event->tag_index, object_index, scale);
			client_script_sounds.definition_indices[client_script_sounds.next] = event->tag_index;
			client_script_sounds.next = (short)((client_script_sounds.next + 1) % CLIENT_SCRIPT_SOUND_COUNT);
		}
		break;
	case _coop_sound_looping_start:
		/* a resent sound that is already playing here is left alone, and so
		is one that has played out here (client_looping_sounds) */
		if (distributed_tag_of_group(event->tag_index, LOOPING_SOUND_DEFINITION_TAG) &&
			looping_sound_definition_get(event->tag_index)->runtime_scripting_sound_index == NONE &&
			client_looping_sound_find(event->tag_index) == NONE)
		{
			/* (one that plays once starts where the host has reached) */
			coop_sound_sync_begin(event->tag_index,
				TEST_FLAG(looping_sound_definition_get(event->tag_index)->flags,
					_looping_sound_fake_impulse_sound_bit) ? event->target : NONE);
			scripted_looping_sound_start(event->tag_index, object_index, scale);
			client_looping_sound_started(event->tag_index);
		}
		break;
	case _coop_sound_looping_stop:
		if (distributed_tag_of_group(event->tag_index, LOOPING_SOUND_DEFINITION_TAG))
		{
			client_looping_sound_forget(event->tag_index);
			coop_sound_sync_end(event->tag_index);
			scripted_looping_sound_stop(event->tag_index);
		}
		break;
	default:
		break;
	}
}

static void client_apply_effect(
	struct distributed_coop_event const *event)
{
	long object_index;
	struct object_datum *object;
	struct model *model;

	if (!distributed_tag_of_group(event->tag_index, EFFECT_DEFINITION_TAG))
		return;
	if (event->type == _coop_effect_at_flag)
	{
		if (event->value >= 0 && event->value < global_scenario_get()->cutscene_flags.count)
			hs_effect_new(event->tag_index, event->value);
		return;
	}
	object_index = object_find(event->name_index, event->object_index, event->definition_index, _object_mask_all);
	object = object_index != NONE ? object_get(object_index) : NULL;
	model = object && object_definition_get(object->definition_index)->object.model.index != NONE ?
		model_definition_get(object_definition_get(object->definition_index)->object.model.index) : NULL;
	if (model && event->value >= 0 && event->value < model->markers.count)
	{
		hs_effect_new_from_object_marker(event->tag_index, object_index,
			TAG_BLOCK_GET_ELEMENT(&model->markers, event->value, struct model_marker)->name);
	}
}

/* the name of a marker of the object's model by its index there; "" (the
object's origin) for NONE or one it lacks */
static char const *object_marker_name(
	long object_index,
	short marker_index)
{
	long model_index = object_definition_get(object_get(object_index)->definition_index)->object.model.index;
	struct model *model = model_index != NONE ? model_definition_get(model_index) : NULL;

	if (!model || marker_index < 0 || marker_index >= model->markers.count)
		return "";
	return TAG_BLOCK_GET_ELEMENT(&model->markers, marker_index, struct model_marker)->name;
}

/* the index of a marker of the object's model by its name, NONE for "" or
one it lacks */
static short object_marker_index(
	long object_index,
	char const *marker_name)
{
	long model_index = object_definition_get(object_get(object_index)->definition_index)->object.model.index;

	return model_index != NONE && marker_name && marker_name[0] ? model_find_marker(model_index, marker_name) : NONE;
}

/* An attach or a detach. The parent is object_index, name_index and
definition_index; the child is target, with its definition in tag_index and
its name index in reals[0]; value and frame are the parent's and the child's
markers. */
/* client: an item (a weapon, equipment) the host's scripts hung on another
object is shown. A copy made of an item the host had attached or carried
waits hidden for a unit's inventory to place it (network_objects.c); hung by
a script on a parent of the host's (c40's Index), no inventory places it, and
it stayed hidden. One in a unit's inventory is left to it. */
static void client_show_attached_item(
	long child_index)
{
	struct object_datum *child = object_try_and_get(child_index);

	if (!child || !TEST_FLAG(_object_mask_item, child->object.type) ||
		TEST_FLAG(item_get(child_index)->item.flags, _item_attached_to_unit_bit) ||
		!TEST_FLAG(child->object.flags, _object_invisible_bit))
	{
		return;
	}
	error(_error_silent, "co-op: %s %ld shown, hung on %s by the host's scripts", coop_trace_tag(child_index), child_index,
		coop_trace_tag(child->object.parent_object_index));
	object_set_visibility(child_index, TRUE);
}

/* FALSE while its parent or child is not here (client_hold_event) */
static boolean client_try_attach(
	struct distributed_coop_event const *event)
{
	long parent_index = object_find(event->name_index, event->object_index, event->definition_index, _object_mask_all);
	long child_index = object_find((short)PIN(event->reals[0], -1.0f, 32767.0f), event->target, event->tag_index,
		_object_mask_all);
	long ancestor_index;
	boolean off_map;

	if (parent_index == NONE || child_index == NONE)
		return FALSE;
	if (parent_index == child_index)
		return TRUE;
	/* a resent attach this machine already has (shown, below) */
	if (event->type == _coop_attach && object_get(child_index)->object.parent_object_index == parent_index)
	{
		client_show_attached_item(child_index);
		return TRUE;
	}
	/* an item an update called carried is off the map and hidden here
	(network_objects.c). One in a unit's inventory here waits for that unit's
	next inventory. Any other goes back on the map for the attach, as an object
	state would put it back; an inventory that takes it later takes it off
	again. (objects_scripting_attach leaves a child with a parent as it is) */
	off_map = event->type == _coop_attach && object_get(child_index)->object.parent_object_index == NONE &&
		!TEST_FLAG(object_get(child_index)->object.flags, _object_connected_to_map_bit);
	if (off_map && TEST_FLAG(_object_mask_item, object_get(child_index)->object.type) &&
		TEST_FLAG(item_get(child_index)->item.flags, _item_attached_to_unit_bit))
	{
		return TRUE;
	}
	/* (not to one of its own children, which objects.c cannot do: copies
	of the hierarchy that differ here, or a host's mistake) */
	for (ancestor_index = object_get(parent_index)->object.parent_object_index; event->type == _coop_attach &&
		ancestor_index != NONE; ancestor_index = object_get(ancestor_index)->object.parent_object_index)
	{
		if (ancestor_index == child_index)
			return TRUE;
	}
	if (event->type == _coop_detach)
		objects_scripting_detach(parent_index, child_index);
	else
	{
		if (off_map)
		{
			object_reconnect_to_map(child_index, NULL);
			object_set_visibility(child_index, TRUE);
		}
		objects_scripting_attach(parent_index, object_marker_name(parent_index, event->value), child_index,
			object_marker_name(child_index, event->frame));
		client_show_attached_item(child_index);
	}
	return TRUE;
}

static void client_apply_attach(
	struct distributed_coop_event const *event)
{
	if (!client_try_attach(event))
		client_hold_event(event);
}

/* client: the host reverted (a skipped cutscene: either player's skip), so
the cutscene's audio stops here as the host's revert stopped it there: every
impulse sound (its dialogue, its animations' and effects' sounds, not only
the last script lines) and every script loop, cut off at once as the host's
sound_stop_all cuts them. A loop stopped as the scripts stop one lets a
one-shot (a cutscene's music and foley) play to its end: it played on here
through the level. The loops the host's saved game kept come again
(host_send_looping_sounds's refresh, behind the revert's event). (port: only
the last sixteen script lines were stopped, and the rest of a skipped
cutscene played on.) */
static void client_stop_script_sounds(
	void)
{
	short index;

	sound_port_stop_impulses();
	game_sound_port_cut_scripted_loops();
	for (index = 0; index < client_looping_sounds.count; index++)
		coop_sound_sync_end(client_looping_sounds.definition_indices[index]);
	client_looping_sounds.count = 0;

	for (index = 0; index < CLIENT_SCRIPT_SOUND_COUNT; index++)
	{
		long definition_index = client_script_sounds.definition_indices[index];

		if (definition_index != NONE && distributed_tag_of_group(definition_index, SOUND_DEFINITION_TAG))
			sound_stop_impulse(sound_definition_get(definition_index)->scripting_sound_index);
		client_script_sounds.definition_indices[index] = NONE;
	}
}

static void client_apply_event(
	struct distributed_coop_event const *event)
{
	switch (event->kind)
	{
	case _coop_event_sound:
		client_apply_sound(event);
		break;
	case _coop_event_title:
		if (event->value >= 0 && event->value < global_scenario_get()->cutscene_chapter_titles.count)
			cinematic_set_title_delayed(event->value, PIN(event->reals[0], 0.0f, 60.0f));
		break;
	case _coop_event_hud:
		client_apply_hud(event);
		break;
	case _coop_event_player_effect:
		client_apply_player_effect(event);
		break;
	case _coop_event_nav_point:
		client_apply_nav_point(event);
		break;
	case _coop_event_unit_animation:
		client_apply_unit_animation(event);
		break;
	case _coop_event_scenery_animation:
		client_apply_scenery_animation(event, FALSE);
		break;
	case _coop_event_scenery_animation_resync:
		client_apply_scenery_animation(event, TRUE);
		break;
	case _coop_event_effect:
		client_apply_effect(event);
		break;
	case _coop_event_attach:
		client_apply_attach(event);
		break;
	case _coop_event_reverted:
		client_stop_script_sounds();
		break;
	case _coop_event_unit_animation_resync:
		client_apply_unit_animation_resync(event);
		break;
	case _coop_event_surface_broken:
		if (event->frame == global_structure_bsp_index)
		{
			real_point3d epicenter = { event->reals[0], event->reals[1], event->reals[2] };

			breakable_surface_port_break(event->value, &epicenter);
		}
		break;
	case _coop_event_unit_open:
		if (!client_start_unit_open(event, 0))
			client_hold_event(event);
		break;
	case _coop_event_reflection_tint:
		if (distributed_real_valid(event->reals[0]) && distributed_real_valid(event->reals[1]) &&
			distributed_real_valid(event->reals[2]))
		{
			real alpha = (real)event->value / REFLECTION_TINT_ALPHA_SCALE;

			if (!global_rasterizer_model_ambient_reflection_tint ||
				global_rasterizer_model_ambient_reflection_tint->alpha != alpha ||
				global_rasterizer_model_ambient_reflection_tint->red != event->reals[0] ||
				global_rasterizer_model_ambient_reflection_tint->green != event->reals[1] ||
				global_rasterizer_model_ambient_reflection_tint->blue != event->reals[2])
			{
				error(_error_silent, "co-op: reflection tint %.2f %.2f %.2f %.2f as the host's", alpha,
					event->reals[0], event->reals[1], event->reals[2]);
			}
			rasterizer_model_ambient_reflection_tint(alpha, event->reals[0], event->reals[1], event->reals[2]);
		}
		break;
	default:
		break;
	}
}

/* client: the HUD settings in the host's presentation */
static void client_apply_hud_state(
	struct distributed_coop_presentation const *presentation)
{
	struct hud_timer_state timer;

	hud_scripted_globals->show_hud = TEST_FLAG(presentation->flags, _presentation_show_hud_bit);
	hud_scripted_globals->show_hud_help_text = TEST_FLAG(presentation->flags, _presentation_show_help_text_bit);
	hud_unit_port_set_script_flags(presentation->unit_hud_flags);
	hud_weapon_port_set_script_flags(presentation->weapon_hud_flags);
	timer.reference_time = presentation->timer_reference_time;
	timer.ticks = presentation->timer_ticks;
	timer.flash_cutoff = presentation->timer_flash_cutoff;
	timer.x = presentation->timer_x;
	timer.y = presentation->timer_y;
	timer.corner = presentation->timer_corner;
	timer.paused = TEST_FLAG(presentation->flags, _presentation_timer_paused_bit);
	timer.enabled = TEST_FLAG(presentation->flags, _presentation_timer_enabled_bit);
	hud_messaging_port_timer_set(&timer);
}

/* the players in the game */
static short coop_player_count(
	void)
{
	struct data_iterator iterator;
	short count = 0;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
		count++;

	return count;
}

/* host: the player's friendly fire, begun again for a new player in the place
of one who left (NULL: no such player) */
static struct friendly_fire_player *host_friendly_fire_player(
	long player_index)
{
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	struct friendly_fire_player *entry;

	if (player_index == NONE || absolute_index >= MAXIMUM_TRACKED_PLAYERS)
		return NULL;
	entry = &host_friendly_fire[absolute_index];
	if (entry->player_index != player_index)
	{
		csmemset(entry, 0, sizeof(*entry));
		entry->player_index = player_index;
	}
	return entry;
}

/* host, each tick: the host's own players' choice, and how long each player
has been away from the controls. The input the tick ran for them shows them
there if a button was pressed or let go, or a stick or the trigger is held
(the game itself turns a player's view and chooses their weapon). */
static void host_friendly_fire_update(
	void)
{
	long update_number = update_server_ticked_update_number();
	short action_count = 0;
	struct player_action const *actions =
		update_number != NONE ? update_server_update_actions(update_number, &action_count) : NULL;
	struct data_iterator iterator;
	struct player_datum *player;

	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short absolute_index = (short)DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		struct friendly_fire_player *entry = host_friendly_fire_player(iterator.datum_index);
		struct player_action const *action;

		if (!entry)
			continue;
		if (player->local_player_index != NONE)
			entry->declined = !network_coop_own_friendly_fire();
		if (!actions || absolute_index >= action_count)
			continue;
		action = &actions[absolute_index];
		if (action->control_flags != entry->control_flags || action->throttle.i != 0.0f ||
			action->throttle.j != 0.0f || action->primary_trigger != 0.0f)
		{
			entry->idle_ticks = 0;
		}
		else if (entry->idle_ticks <= FRIENDLY_FIRE_AWAY_TICKS)
		{
			entry->idle_ticks++;
		}
		entry->control_flags = action->control_flags;
	}
}

static boolean tag_name_has(
	long definition_index,
	char const *text)
{
	return definition_index != NONE && strstr(tag_get_name(definition_index), text) != NULL;
}

/* each tick: every player's unit at the players' maximum vitality. The
host's own units get their current vitality full, as the scripts' set does;
a client's follows the host's damage states. */
static void players_vitality_keep(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (!players_vitality.set)
		return;
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		struct object_datum *unit = object_try_and_get(player->unit_index);

		if (!unit || (unit->object.maximum_body_vitality == players_vitality.maximum_body &&
			unit->object.maximum_shield_vitality == players_vitality.maximum_shield))
		{
			continue;
		}
		if (coop_host())
			object_initialize_vitality(player->unit_index, &players_vitality.maximum_body, &players_vitality.maximum_shield);
		else
		{
			unit->object.maximum_body_vitality = players_vitality.maximum_body;
			unit->object.maximum_shield_vitality = players_vitality.maximum_shield;
		}
	}
}

/* ---------- public code */

void network_coop_new_game(
	void)
{
	csmemset(&coop_presentation, 0, sizeof(coop_presentation));
	coop_presentation.camera_object_index = NONE;
	coop_presentation.first_person_unit_index = NONE;
	coop_presentation.view_latest.object_index = NONE;
	coop_presentation.view_previous.object_index = NONE;
	csmemset(&coop_events, 0, sizeof(coop_events));
	client_pending_events.count = 0;
	csmemset(&coop_opening, 0, sizeof(coop_opening));
	csmemset(&client_held_events, 0, sizeof(client_held_events));
	csmemset(&client_function_values, 0, sizeof(client_function_values));
	csmemset(&host_devices, 0, sizeof(host_devices));
	csmemset(&client_devices, 0, sizeof(client_devices));
	csmemset(client_names_differing, 0, sizeof(client_names_differing));
	csmemset(client_script_sounds.definition_indices, NONE, sizeof(client_script_sounds.definition_indices));
	csmemset(host_sent_transforms, 0, sizeof(host_sent_transforms));
	csmemset(host_sent_looks, 0, sizeof(host_sent_looks));
	csmemset(host_sent_devices, 0, sizeof(host_sent_devices));
	csmemset(host_player_structure_bsps, NONE, sizeof(host_player_structure_bsps));
	csmemset(host_friendly_fire, 0, sizeof(host_friendly_fire));
	csmemset(&host_sent_screen_effect, 0, sizeof(host_sent_screen_effect));
	csmemset(&host_resend, 0, sizeof(host_resend));
	csmemset(&checkpoint_players, 0, sizeof(checkpoint_players));
	csmemset(&players_vitality, 0, sizeof(players_vitality));
	host_attachment_count = 0;
	host_looping_sound_count = 0;
	host_looping_sound_stop_count = 0;
	client_looping_sounds.count = 0;
	coop_sound_sync_reset();
	host_hud_state.objective = NONE;
	host_hud_state.nav_point_count = 0;
	skip_vote_clear();
	skip_vote.offered = FALSE;
	skip_vote.voters = 0;
	skip_vote.cooldown_until = 0;
	/* (no request left over from the last level; each machine's numbers
	start again) */
	pause_requests.ticks_left = 0;
	csmemset(pause_requests.done_any, 0, sizeof(pause_requests.done_any));
	skip_vote.skip_save_written = FALSE;
	coop_enemies_new_game();
	coop_pickups_new_game();
	coop_vehicles_new_game();
}

/* game_state.c calls only after the checkpoint file was written. This
metadata stays outside the saved image, as the live machine table does. */
void network_coop_checkpoint_saved(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	short machine_index;
	short local_player_index;

	checkpoint_players.valid = FALSE;
	checkpoint_players.count = 0;
	if (!coop_host())
		return;
	csmemset(checkpoint_players.players, NONE, sizeof(checkpoint_players.players));
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);

		if (player->quit_out_of_game)
			continue;
		if (!VALID_INDEX(index, MAXIMUM_TRACKED_PLAYERS))
			return;
		checkpoint_players.players[index] = iterator.datum_index;
		checkpoint_players.count++;
	}
	for (machine_index = 0; machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine_index++)
	{
		long *players = machine_get_player_list(machine_index);

		for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
			checkpoint_players.machine_players[machine_index][local_player_index] = players[local_player_index];
	}
	checkpoint_players.valid = checkpoint_players.count > 0;
}

static boolean checkpoint_players_match(
	void)
{
	struct data_iterator iterator;
	struct player_datum *player;
	short count = 0;
	short machine_index;
	short local_player_index;

	if (!checkpoint_players.valid)
		return FALSE;
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);

		if (player->quit_out_of_game)
			continue;
		if (!VALID_INDEX(index, MAXIMUM_TRACKED_PLAYERS) ||
			checkpoint_players.players[index] != iterator.datum_index)
		{
			return FALSE;
		}
		count++;
	}
	if (count != checkpoint_players.count)
		return FALSE;
	for (machine_index = 0; machine_index < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine_index++)
	{
		long *players = machine_get_player_list(machine_index);

		for (local_player_index = 0; local_player_index < MAXIMUM_LOCAL_PLAYERS; local_player_index++)
		{
			if (checkpoint_players.machine_players[machine_index][local_player_index] != players[local_player_index])
				return FALSE;
		}
	}
	return TRUE;
}

/* Only the host chooses. Unknown values use the automatic policy too;
PUBLIC is a visibility choice, including games protected by a password. */
/* whether the game hosted is public, for network.coop_team_wipe "auto": a
player's listed lobby (p2p_hosting_listed), or a dedicated server's
server.public with internet play, which its lobby's own flag does not say */
static boolean network_coop_hosting_public(
	void)
{
	if (halo_server_mode())
		return config_boolean("server.public") && config_boolean("network.online");
	return p2p_hosting_listed() != 0;
}

boolean network_coop_wipe_reverts(
	void)
{
	/* (a team wiped reverts to the last checkpoint, as split screen's does,
	whatever network.coop_team_wipe says) */
	if (!coop_host())
		return FALSE;
	if (!checkpoint_players_match())
	{
		error(_error_silent, "co-op: team wipe respawns without a revert: no checkpoint with the current players and machines");
		return FALSE;
	}
	return TRUE;
}

/* A network game on a campaign scenario with no game engine. Checking the
scenario matters: the main menu's scene keeps running while a network game
is set up, also with no game engine, and it is not co-op. */
boolean network_coop_active(
	void)
{
	short connection = game_connection();

	return (connection == _game_connection_network_server || connection == _game_connection_network_client) &&
		global_scenario && global_scenario->type == _scenario_type_solo && !game_engine_running();
}

boolean network_coop_player_collisions(
	void)
{
	struct network_game *game;

	if (!network_coop_active() || !(game = network_game_get_game()))
		return TRUE;
	return !TEST_FLAG(game->cooperative_flags, _network_game_cooperative_no_player_collisions_bit);
}

boolean network_coop_ally_friendly_fire(
	void)
{
	struct network_game *game;

	if (!network_coop_active() || !(game = network_game_get_game()))
		return TRUE;
	return !TEST_FLAG(game->cooperative_flags, _network_game_cooperative_no_ally_friendly_fire_bit);
}

/* (always: the players hurt each other, as split screen's do, whatever
network.coop_own_friendly_fire says) */
boolean network_coop_own_friendly_fire(
	void)
{
	return TRUE;
}

void network_coop_note_player_friendly_fire(
	long player_index,
	boolean friendly_fire)
{
	struct friendly_fire_player *entry = coop_host() ? host_friendly_fire_player(player_index) : NULL;

	if (entry)
		entry->declined = !friendly_fire;
}

boolean network_coop_players_friendly_fire(
	long attacker_player_index,
	long victim_player_index)
{
	struct friendly_fire_player *attacker, *victim;

	/* (a client deals no damage, and a player's own fire is the game's) */
	if (!coop_host() || attacker_player_index == victim_player_index)
		return TRUE;
	attacker = host_friendly_fire_player(attacker_player_index);
	victim = host_friendly_fire_player(victim_player_index);
	if (!attacker || !victim)
		return TRUE;
	/* one who is away is hurt whatever either chose; else both must play
	with it */
	return victim->idle_ticks > FRIENDLY_FIRE_AWAY_TICKS || (!attacker->declined && !victim->declined);
}

boolean network_coop_player_away(
	long player_index)
{
	struct friendly_fire_player *entry;

	if (!coop_host())
		return FALSE;
	entry = host_friendly_fire_player(player_index);
	return entry && entry->idle_ticks > FRIENDLY_FIRE_AWAY_TICKS;
}

boolean network_coop_host_dedicated(
	void)
{
	struct network_game *game;

	if (game_connection() == _game_connection_network_server)
		return halo_server_mode() != 0;
	if (!network_coop_active() || !(game = network_game_get_game()))
		return FALSE;
	return TEST_FLAG(game->cooperative_flags, _network_game_cooperative_dedicated_bit);
}

boolean network_coop_bsp_switch_majority(
	void)
{
	return coop_host() && halo_server_mode() && strcmp(config_string("server.coop_bsp_switch"), "anyone") != 0;
}

long network_coop_bsp_switch_cooldown_ticks(
	void)
{
	long seconds;

	if (!coop_host() || !halo_server_mode())
		return 0;
	seconds = config_integer("server.coop_bsp_switch_cooldown_seconds");
	return seconds < 0 ? 0 : MIN(seconds, 300) * TICKS_PER_SECOND;
}

/* how often a player waiting at a loading zone is told so */
#define BSP_SWITCH_WAITING_TICKS (3 * TICKS_PER_SECOND)

void network_coop_tell_bsp_switch_waiting(
	long player_index,
	long more,
	long in,
	long total)
{
	static long told_times[MAXIMUM_TRACKED_PLAYERS];
	long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	long machine_index = distributed_player_machine((short)absolute_index);
	char text[128];

	if (!coop_host() || absolute_index >= MAXIMUM_TRACKED_PLAYERS ||
		(told_times[absolute_index] && game_time_get() - told_times[absolute_index] < BSP_SWITCH_WAITING_TICKS &&
			game_time_get() >= told_times[absolute_index]))
	{
		return;
	}
	told_times[absolute_index] = game_time_get() ? game_time_get() : 1;
	if (more > 0)
		snprintf(text, sizeof(text), "Waiting for %ld more player%s to cross (%ld of %ld)", more, more == 1 ? "" : "s",
			in, total);
	else
		snprintf(text, sizeof(text), "The loading zone opens in %ld seconds", total);
	if (machine_index == NONE)
	{
		short local_player_index = player_get(player_index)->local_player_index;
		wchar_t wide[128];
		long index;

		if (local_player_index == NONE)
			return;
		for (index = 0; text[index] && index < (long)NUMBEROF(wide) - 1; index++)
			wide[index] = (wchar_t)(unsigned char)text[index];
		wide[index] = 0;
		hud_print_message(local_player_index, wide);
		return;
	}
	distributed_send_notice_to_machine(machine_index, text);
}

void network_coop_note_bsp_switch(
	short from,
	short to,
	long const *player_indices,
	long count)
{
	char names[96] = "", notice[160];
	struct server_json json;
	long index;

	if (!coop_host())
		return;
	server_json_begin(&json);
	server_json_object_begin(&json, NULL);
	server_json_string(&json, "event", "coop_bsp_switch");
	server_json_integer(&json, "from", from);
	server_json_integer(&json, "to", to);
	server_json_array_begin(&json, "players");
	for (index = 0; index < count; index++)
	{
		char name[16] = "";

		if (player_indices[index] == NONE)
			continue;
		{
			struct player_datum *player = player_get(player_indices[index]);
			long character;

			/* (printable ASCII of the player's name) */
			for (character = 0; character < (long)NUMBEROF(player->name) && player->name[character] &&
				character < (long)sizeof(name) - 1; character++)
			{
				name[character] = player->name[character] >= 0x20 && player->name[character] < 0x7F ?
					(char)player->name[character] : '?';
			}
			name[character] = 0;
		}
		server_json_string(&json, NULL, name);
		if (strlen(names) + strlen(name) + 3 < sizeof(names))
		{
			if (names[0])
				strcat(names, index == count - 1 ? " and " : ", ");
			strcat(names, name);
		}
	}
	server_json_array_end(&json);
	server_json_object_end(&json);
	if (halo_server_mode())
	{
		server_event_add("game", server_json_text(&json));
		server_log(_server_log_info, "coop", "the loading zone to part %d crossed by %s (from part %d)", to,
			names[0] ? names : "nobody", from);
	}
	server_json_free(&json);
	snprintf(notice, sizeof(notice), "%s moved the team on", names[0] ? names : "A player");
	distributed_send_notice(notice);
}

/* a dedicated server's co-op entry's riding rule (NONE: the entry gives
none), set for every entry it applies so the next cannot inherit it */
static short riding_entry_rule = NONE;

void network_game_port_vehicle_riding_entry(
	short rule)
{
	riding_entry_rule = rule == NONE || rule == FALSE ? rule : TRUE;
}

/* the host's decision for the game about to start, the only writer of the
riding bit: it is made from this game alone, so nothing of an earlier game
(a co-op game's option, a gametype's flag) is carried over */
void network_game_port_vehicle_riding_start(
	struct network_game *game)
{
	boolean riding = vehicle_riding_decide(
		game->variant.game_engine_index != game_engine_none,
		TEST_FLAG(game->variant.universal_variant.flags, _game_variant_vehicle_riding_bit),
		config_boolean("network.vehicle_riding") != 0,
		riding_entry_rule,
		halo_server_mode() != 0,
		config_boolean("server.vehicle_riding_override_gametype") != 0);

	SET_FLAG(game->cooperative_flags, _network_game_cooperative_vehicle_riding_bit, riding);
}

/* whether the host's decision for the running game is to carry players standing on a vehicle (bit 3 of the
cooperative_flags, which travel with every settings send: vehicle_riding.c) */
boolean network_game_port_vehicle_riding(
	void)
{
	struct network_game *game = network_game_get_game();

	return game && TEST_FLAG(game->cooperative_flags, _network_game_cooperative_vehicle_riding_bit);
}

boolean network_coop_devices_remote(
	void)
{
	return coop_client();
}

/* units.c: a vehicle left the vehicle carrying it. When a Pelican drops a
Warthog in a larger game, the host drops more beside it, so every player has
a ride: one Warthog for every four players, at most five. They go side by
side, alternately left and right, each only where no wall stands between it
and the first, and reach the clients as any vehicle does. */
void network_coop_vehicle_dropped(
	long vehicle_index,
	long carrier_index)
{
	struct object_datum const *vehicle = object_get(vehicle_index);
	short wanted = (short)MIN((coop_player_count() + PLAYERS_PER_DROPPED_VEHICLE - 1) / PLAYERS_PER_DROPPED_VEHICLE,
		MAXIMUM_DROPPED_VEHICLES) - 1;
	real_vector3d left;
	short spot, placed = 0;

	if (!coop_host() || wanted <= 0 || !tag_name_has(vehicle->definition_index, "warthog") ||
		!tag_name_has(object_get(carrier_index)->definition_index, "pelican"))
	{
		return;
	}
	cross_product3d(&vehicle->object.up, &vehicle->object.forward, &left);
	for (spot = 1; spot <= 2 * MAXIMUM_DROPPED_VEHICLES && placed < wanted; spot++)
	{
		/* (1.5 world units apart: a Warthog's width and a gap) */
		real distance = 1.5f * ((spot + 1) / 2) * (spot % 2 ? 1.0f : -1.0f);
		struct object_placement_data data;
		struct collision_result collision;
		real_vector3d offset;

		scale_vector3d(&left, distance, &offset);
		if (collision_test_vector(FLAG(_collision_test_structure_bit), &vehicle->object.position, &offset, NONE,
			&collision))
		{
			continue;
		}
		object_placement_data_new(&data, vehicle->definition_index, NONE);
		point_from_line3d(&vehicle->object.position, &offset, 1.0f, &data.position);
		data.forward = vehicle->object.forward;
		data.up = vehicle->object.up;
		data.translational_velocity = vehicle->object.translational_velocity;
		if (object_new(&data) != NONE)
			placed++;
	}
	error(_error_silent, "co-op: a Pelican dropped %d more Warthogs for %d players", placed, coop_player_count());
}

/* unit_scripting_commands.c: the scripts set a unit's maximum (maximum
TRUE) or current vitality. Campaign scripts name only player0 for what
every player should have, so in co-op a player's is set on every player's
unit, and a maximum is kept for those spawned later and sent to the
clients. FALSE if the unit isn't a co-op player's, for the caller to set. */
boolean network_coop_set_players_vitality(
	long unit_index,
	boolean maximum,
	real body,
	real shield)
{
	struct data_iterator iterator;
	struct player_datum *player;

	if (!coop_host() || player_index_from_unit_index(unit_index) == NONE)
		return FALSE;
	if (maximum)
	{
		players_vitality.set = TRUE;
		players_vitality.maximum_body = body;
		players_vitality.maximum_shield = shield;
	}
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		struct object_datum *unit = object_try_and_get(player->unit_index);

		if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		if (maximum)
			object_initialize_vitality(player->unit_index, &body, &shield);
		else
			unit_scripting_set_current_vitality_of(player->unit_index, body, shield);
	}
	return TRUE;
}

void network_coop_note_device_snap(
	short group_index)
{
	if (coop_host() && group_index >= 0 && group_index < MAXIMUM_DEVICE_GROUPS)
		host_devices.snap_counts[group_index]++;
}

/* index of the looping sound in host_looping_sounds, or NONE */
static short host_looping_sound_find(
	long definition_index)
{
	short index;

	for (index = 0; index < host_looping_sound_count; index++)
	{
		if (host_looping_sounds[index].definition_index == definition_index)
			return index;
	}
	return NONE;
}

/* the most a sound plays, its linked permutations together, in
milliseconds, or 0 for none (coop_sound_sync.c: the tag's
longest_permutation_length is a single permutation's, a little over a second
of a cutscene's music of 86) */
static long looping_sound_part_milliseconds(
	long sound_index)
{
	long length;

	if (sound_index == NONE)
		return 0;
	length = coop_sound_sync_sound_milliseconds(sound_index);
	return PIN(length, 0, MAXIMUM_LOOPING_SOUND_PART_MILLISECONDS);
}

/* the most ticks a looping sound that plays once can take (each track's
start, loop and stop sounds, the longer of a loop or stop and its
alternate), or 0 for one that does not play once or whose sounds give no
length */
static long looping_sound_play_once_ticks(
	long definition_index)
{
	struct looping_sound_definition *definition = looping_sound_definition_get(definition_index);
	long longest = 0;
	long track_index;

	if (!TEST_FLAG(definition->flags, _looping_sound_fake_impulse_sound_bit))
		return 0;
	for (track_index = 0; track_index < definition->tracks.count && track_index < MAXIMUM_TRACKS_PER_LOOPING_SOUND;
		track_index++)
	{
		struct looping_sound_track *track =
			TAG_BLOCK_GET_ELEMENT(&definition->tracks, track_index, struct looping_sound_track);
		long length = looping_sound_part_milliseconds(track->start_sound.index) +
			MAX(looping_sound_part_milliseconds(track->loop_sound.index),
				looping_sound_part_milliseconds(track->alternate_loop_sound.index)) +
			MAX(looping_sound_part_milliseconds(track->stop_sound.index),
				looping_sound_part_milliseconds(track->alternate_stop_sound.index));

		longest = MAX(longest, length);
	}
	return longest * TICKS_PER_SECOND / 1000;
}

static void host_resend_looping_sound_stops(
	void)
{
	short index;

	for (index = host_looping_sound_stop_count - 1; index >= 0; index--)
	{
		struct distributed_coop_event *event;

		if (host_looping_sound_stops[index].ticks > 1)
		{
			host_looping_sound_stops[index].ticks--;
			continue;
		}
		event = event_new(_coop_event_sound);
		if (!event)
			return;
		event->type = _coop_sound_looping_stop;
		event->tag_index = host_looping_sound_stops[index].definition_index;
		if (--host_looping_sound_stops[index].retries)
			host_looping_sound_stops[index].ticks = LOOPING_SOUND_STOP_INTERVAL_TICKS;
		else
			host_looping_sound_stops[index] = host_looping_sound_stops[--host_looping_sound_stop_count];
	}
}

/* host, each tick: a looping sound that stopped without the scripts
stopping it (it ended, or a skipped cutscene's revert took it) is stopped on
the clients too; one that plays once is ended where nothing draws once it
has had the time to play (host_looping_sounds); the rest are started again
with the resent state */
static void host_send_looping_sounds(
	void)
{
	short index = 0;

	host_resend_looping_sound_stops();
	while (index < host_looping_sound_count)
	{
		long definition_index = host_looping_sounds[index].definition_index;
		long length = debug_no_drawing ? host_looping_sounds[index].length : 0;
		long played = game_time_get() - host_looping_sounds[index].start_time;
		struct distributed_coop_event *event;

		if (length > 0 && played >= length + LOOPING_SOUND_END_MARGIN_TICKS &&
			looping_sound_definition_get(definition_index)->runtime_scripting_sound_index != NONE)
		{
			scripted_looping_sound_stop(definition_index);
			continue;
		}
		if (looping_sound_definition_get(definition_index)->runtime_scripting_sound_index == NONE)
		{
			short count = host_looping_sound_count;

			network_coop_note_sound(_coop_sound_looping_stop, definition_index, NONE, 0.0f);
			/* (if both queues were full the sound is still here for the next tick) */
			if (host_looping_sound_count == count)
				index++;
			continue;
		}
		if (host_resend.refresh && !(length > 0 && played + LOOPING_SOUND_END_MARGIN_TICKS >= length) &&
			(event = event_new(_coop_event_sound)) != NULL)
		{
			event->type = _coop_sound_looping_start;
			event->tag_index = definition_index;
			event->object_index = host_looping_sounds[index].object_index;
			event->reals[0] = host_looping_sounds[index].scale;
			/* (one that plays once: how long ago, so a machine that starts it
			now starts it where this one is) */
			if (host_looping_sounds[index].length > 0 && played > 0)
				event->target = played * 1000 / TICKS_PER_SECOND;
		}
		index++;
	}
}

void network_coop_note_sound(
	short kind,
	long definition_index,
	long object_index,
	real scale)
{
	struct distributed_coop_event *event = event_new(_coop_event_sound);
	short index;

	/* (the host still has to remember starts and stops when the queue is full) */
	if (event)
	{
		event->type = (byte)kind;
		event->tag_index = definition_index;
		event->object_index = object_index;
		event->reals[0] = scale;
	}
	else if (!coop_host())
		return;

	index = host_looping_sound_find(definition_index);
	if (kind == _coop_sound_looping_stop && index != NONE)
	{
		if (!event && host_looping_sound_stop_count == MAXIMUM_LOOPING_SOUNDS)
			return;
		host_looping_sounds[index] = host_looping_sounds[--host_looping_sound_count];
		if (host_looping_sound_stop_count < MAXIMUM_LOOPING_SOUNDS)
		{
			index = host_looping_sound_stop_count++;
			host_looping_sound_stops[index].definition_index = definition_index;
			host_looping_sound_stops[index].ticks = event ? LOOPING_SOUND_STOP_INTERVAL_TICKS : 0;
			host_looping_sound_stops[index].retries = LOOPING_SOUND_STOP_RETRIES;
		}
	}
	else if (kind == _coop_sound_looping_start)
	{
		short stop;

		for (stop = 0; stop < host_looping_sound_stop_count; stop++)
		{
			if (host_looping_sound_stops[stop].definition_index == definition_index)
			{
				host_looping_sound_stops[stop] = host_looping_sound_stops[--host_looping_sound_stop_count];
				break;
			}
		}
		if (index == NONE && host_looping_sound_count < MAXIMUM_LOOPING_SOUNDS)
			index = host_looping_sound_count++;
		if (index != NONE)
		{
			host_looping_sounds[index].definition_index = definition_index;
			host_looping_sounds[index].object_index = object_index;
			host_looping_sounds[index].scale = scale;
			host_looping_sounds[index].start_time = game_time_get();
			host_looping_sounds[index].length = looping_sound_play_once_ticks(definition_index);
		}
	}
}

void network_coop_note_title(
	short title_index,
	real delay)
{
	struct distributed_coop_event *event = event_new(_coop_event_title);

	if (!event)
		return;
	event->value = title_index;
	event->reals[0] = delay;
}

void network_coop_note_hud(
	short kind,
	short value)
{
	struct distributed_coop_event *event = event_new(_coop_event_hud);

	if (!event)
		return;
	event->type = (byte)kind;
	event->value = value;
	/* (help text shows only while the scripts show it; the presentation
	saying so comes a little after the event, so the event carries it) */
	event->frame = (short)hud_scripted_globals->show_hud_help_text;
	if (kind == _coop_hud_objective)
		host_hud_state.objective = value;
}

void network_coop_note_player_effect(
	short kind,
	real a,
	real b,
	real c)
{
	struct distributed_coop_event *event = event_new(_coop_event_player_effect);

	if (!event)
		return;
	event->type = (byte)kind;
	event->reals[0] = a;
	event->reals[1] = b;
	event->reals[2] = c;
}

static void send_nav_point(
	short kind,
	short nav_index,
	long target,
	long marker,
	real vertical_offset)
{
	struct distributed_coop_event *event = event_new(_coop_event_nav_point);

	if (!event)
		return;
	event->type = (byte)kind;
	event->value = nav_index;
	event->target = target;
	event->object_index = marker;
	event->reals[0] = vertical_offset;
}

/* host: whether a nav point is on an object that is gone or dead, which a
player's HUD drops (hud_update_nav_point_local_player). It is kept, not
forgotten: the list is outside the checkpoint, and a revert brings the
object back with the script that marked it already past. */
static boolean host_nav_point_object_dead(
	short index)
{
	struct object_datum *object;

	if (host_hud_state.nav_points[index].kind != _coop_nav_point_team_object &&
		host_hud_state.nav_points[index].kind != _coop_nav_point_unit_object)
	{
		return FALSE;
	}
	object = object_try_and_get(host_hud_state.nav_points[index].marker);

	return !object || TEST_FLAG(object->object.damage_flags, _object_dead_bit);
}

void network_coop_note_nav_point(
	short kind,
	short nav_index,
	long target,
	long marker,
	real vertical_offset)
{
	short index;

	if (!coop_host())
		return;
	send_nav_point(kind, nav_index, target, marker, vertical_offset);
	for (index = 0; index < host_hud_state.nav_point_count; index++)
	{
		if (host_hud_state.nav_points[index].kind == kind && host_hud_state.nav_points[index].target == target &&
			host_hud_state.nav_points[index].marker == marker)
		{
			break;
		}
	}
	if (nav_index == NONE)
	{
		if (index < host_hud_state.nav_point_count)
			host_hud_state.nav_points[index] = host_hud_state.nav_points[--host_hud_state.nav_point_count];
		return;
	}
	if (index == host_hud_state.nav_point_count)
	{
		/* (full: one on a dead object makes way, the dead kept but never sent) */
		if (index == MAXIMUM_NAV_POINTS)
		{
			for (index = 0; index < host_hud_state.nav_point_count && !host_nav_point_object_dead(index); index++)
			{
			}
			if (index == host_hud_state.nav_point_count)
				return;
		}
		else
		{
			host_hud_state.nav_point_count++;
		}
	}
	host_hud_state.nav_points[index].kind = kind;
	host_hud_state.nav_points[index].nav_index = nav_index;
	host_hud_state.nav_points[index].target = target;
	host_hud_state.nav_points[index].marker = marker;
	host_hud_state.nav_points[index].vertical_offset = vertical_offset;
}

/* host: the active nav points again (host_resend), and the objective to a
machine that joined (it shows on screen when it comes, so not more often) */
static void host_send_hud_state(
	void)
{
	short index;

	if (!host_resend.refresh)
		return;
	if (host_resend.joined && host_hud_state.objective != NONE)
	{
		struct distributed_coop_event *event = event_new(_coop_event_hud);

		if (event)
		{
			event->type = _coop_hud_objective;
			event->value = host_hud_state.objective;
		}
	}
	for (index = 0; index < host_hud_state.nav_point_count; index++)
	{
		/* (not one on a dead object: a script rarely takes one off a dead
		enemy, and resent, it flashed up on every client until the client
		dropped it again) */
		if (host_nav_point_object_dead(index))
			continue;
		send_nav_point(host_hud_state.nav_points[index].kind, host_hud_state.nav_points[index].nav_index,
			host_hud_state.nav_points[index].target, host_hud_state.nav_points[index].marker,
			host_hud_state.nav_points[index].vertical_offset);
	}
}

void network_coop_note_unit_animation(
	long unit_index,
	long animation_graph_index,
	short animation_index,
	boolean interpolate)
{
	struct distributed_coop_event *event = event_new(_coop_event_unit_animation);

	if (!event)
		return;
	event->object_index = unit_index;
	event->tag_index = animation_graph_index;
	event->value = animation_index;
	event->interpolate = (byte)interpolate;
}

void network_coop_note_unit_open(
	long unit_index,
	boolean open)
{
	struct distributed_coop_event *event;

	event = event_new(_coop_event_unit_open);

	if (!event)
		return;
	event->object_index = unit_index;
	event->value = (short)open;
}

/* unit_custom_animation_at_frame starts the animation and then sets the
frame in the same call, so the start is still queued and unsent: the frame
goes into it */
void network_coop_note_unit_animation_frame(
	long unit_index,
	short frame_index)
{
	short index;

	if (!coop_host())
		return;
	for (index = coop_events.count - 1; index >= 0; index--)
	{
		struct distributed_coop_event *event = &coop_events.events[index];

		if (event->kind == _coop_event_unit_animation && event->object_index == unit_index)
		{
			if (coop_events.sends[index] == 0)
				event->frame = frame_index;
			return;
		}
	}
}

void network_coop_note_scenery_animation(
	long object_index,
	long animation_graph_index,
	short animation_index,
	short frame_index)
{
	struct object_datum *object = object_try_and_get(object_index);
	struct distributed_coop_event *event;

	if (!object || !(event = event_new(_coop_event_scenery_animation)))
		return;
	event->object_index = object_index;
	event->name_index = object->object.name_index;
	event->definition_index = object->definition_index;
	event->tag_index = animation_graph_index;
	event->value = animation_index;
	event->frame = frame_index;
}

/* An attach (with the markers' indexes) or a detach (NONE markers). */
static void send_attach(
	byte type,
	long parent_index,
	short parent_marker_index,
	long child_index,
	short child_marker_index)
{
	struct object_datum *parent = object_try_and_get(parent_index);
	struct object_datum *child = object_try_and_get(child_index);
	struct distributed_coop_event *event;

	if (!parent || !child || !(event = event_new(_coop_event_attach)))
		return;
	event->type = type;
	event->object_index = parent_index;
	event->name_index = parent->object.name_index;
	event->definition_index = parent->definition_index;
	event->target = child_index;
	event->tag_index = child->definition_index;
	event->reals[0] = child->object.name_index;
	event->value = parent_marker_index;
	event->frame = child_marker_index;
}

/* the child's attachment in host_attachments, or NONE */
static short host_attachment_find(
	long child_index)
{
	short index;

	for (index = 0; index < host_attachment_count; index++)
	{
		if (host_attachments[index].child_index == child_index)
			return index;
	}
	return NONE;
}

static void host_send_attachments(
	void)
{
	short index = 0;

	if (!host_resend.refresh)
		return;
	while (index < host_attachment_count)
	{
		struct object_datum *child = object_try_and_get(host_attachments[index].child_index);

		/* the child is gone or has a new parent: forget it */
		if (!child || child->object.parent_object_index != host_attachments[index].parent_index)
		{
			host_attachments[index] = host_attachments[--host_attachment_count];
			continue;
		}
		send_attach(_coop_attach, host_attachments[index].parent_index, host_attachments[index].parent_marker_index,
			host_attachments[index].child_index, host_attachments[index].child_marker_index);
		index++;
	}
}

void network_coop_note_attach(
	long parent_index,
	char const *parent_marker_name,
	long child_index,
	char const *child_marker_name)
{
	short parent_marker_index, child_marker_index;
	short index;

	if (!coop_host() || !object_try_and_get(parent_index) || !object_try_and_get(child_index))
		return;
	parent_marker_index = object_marker_index(parent_index, parent_marker_name);
	child_marker_index = object_marker_index(child_index, child_marker_name);
	send_attach(_coop_attach, parent_index, parent_marker_index, child_index, child_marker_index);

	index = host_attachment_find(child_index);
	if (index == NONE)
	{
		if (host_attachment_count == MAXIMUM_ATTACHMENTS)
			return;
		index = host_attachment_count++;
	}
	host_attachments[index].parent_index = parent_index;
	host_attachments[index].child_index = child_index;
	host_attachments[index].parent_marker_index = parent_marker_index;
	host_attachments[index].child_marker_index = child_marker_index;
}

void network_coop_note_detach(
	long parent_index,
	long child_index)
{
	short index;

	if (!coop_host())
		return;
	send_attach(_coop_detach, parent_index, NONE, child_index, NONE);
	index = host_attachment_find(child_index);
	if (index != NONE)
		host_attachments[index] = host_attachments[--host_attachment_count];
}

void network_coop_note_effect(
	long effect_definition_index,
	short cutscene_flag_index)
{
	struct distributed_coop_event *event = event_new(_coop_event_effect);

	if (!event)
		return;
	event->type = _coop_effect_at_flag;
	event->tag_index = effect_definition_index;
	event->value = cutscene_flag_index;
}

void network_coop_note_surface_broken(
	short breakable_surface_index,
	real_point3d const *epicenter)
{
	struct distributed_coop_event *event = event_new(_coop_event_surface_broken);

	if (!event)
		return;
	event->value = breakable_surface_index;
	event->frame = global_structure_bsp_index;
	event->reals[0] = epicenter->x;
	event->reals[1] = epicenter->y;
	event->reals[2] = epicenter->z;
}

/* host: a few broken surfaces again each refresh, round them all, for a
machine that joined since or lost the message (broken from their middle) */
static void host_send_broken_surfaces(
	void)
{
	enum { SURFACES_PER_REFRESH = 8 };
	static short cursor;
	struct structure_bsp *structure_bsp = global_structure_bsp_get();
	short count = (short)structure_bsp->breakable_surfaces.count;
	short sent = 0;
	short step;

	if (!host_resend.refresh || count <= 0)
		return;
	for (step = 0; step < count && sent < SURFACES_PER_REFRESH; step++)
	{
		short index = (short)((cursor + step) % count);

		if (!breakable_surface_extant(index))
		{
			struct structure_breakable_surface *surface = TAG_BLOCK_GET_ELEMENT(&structure_bsp->breakable_surfaces,
				index, struct structure_breakable_surface);

			network_coop_note_surface_broken(index, &surface->centroid);
			sent++;
		}
	}
	cursor = (short)((cursor + step) % count);
}

void network_coop_note_object_effect(
	long effect_definition_index,
	long object_index,
	char const *marker_name)
{
	struct object_datum *object = object_try_and_get(object_index);
	long model_index = object ? object_definition_get(object->definition_index)->object.model.index : NONE;
	short marker_index = model_index != NONE ? model_find_marker(model_index, marker_name) : NONE;
	struct distributed_coop_event *event;

	if (marker_index == NONE || !(event = event_new(_coop_event_effect)))
		return;
	event->type = _coop_effect_on_marker;
	event->tag_index = effect_definition_index;
	event->object_index = object_index;
	event->name_index = object->object.name_index;
	event->definition_index = object->definition_index;
	event->value = marker_index;
}

/* host: a pause menu request (or a client's skip) done for every machine:
the revert, at the end of the frame (main.c), or the skip, if one is
offered (host_count_skip_votes) */
static void host_pause_request(
	short request,
	long machine_index)
{
	if (request == _coop_pause_request_revert)
	{
		error(_error_silent, "co-op: REVERT TO SAVED (machine %ld)", machine_index);
		main_revert_map();
	}
	else if (request == _coop_pause_request_skip && skip_vote.offered)
	{
		error(_error_silent, "co-op: skip asked (machine %ld)", machine_index);
		skip_vote.voted = TRUE;
	}
	else if (request == _coop_pause_request_restart)
	{
		error(_error_silent, "co-op: RESTART LEVEL (machine %ld)", machine_index);
		main_port_coop_restart();
	}
}

/* (render_interpolation.c) a client's cutscene camera's object, which it
is drawn moving with between ticks as the host's camera point relative to
it is, or NONE */
long network_coop_client_camera_object(
	void)
{
	if (!coop_client() || !coop_presentation.host_camera || !coop_presentation.cinematic_started)
		return NONE;
	return coop_presentation.camera_object_index;
}

boolean network_coop_client_host_view(
	struct network_coop_view *previous,
	struct network_coop_view *latest)
{
	if (!coop_client() || !coop_presentation.view_active)
		return FALSE;
	*latest = coop_presentation.view_latest;
	*previous = coop_presentation.view_previous_valid ? coop_presentation.view_previous : coop_presentation.view_latest;
	return TRUE;
}

boolean network_coop_pause_request(
	short request)
{
	if (request <= _coop_pause_request_none || request >= NUMBER_OF_COOP_PAUSE_REQUESTS)
		return FALSE;
	if (coop_host())
	{
		host_pause_request(request, NONE);
		return TRUE;
	}
	if (!coop_client())
		return FALSE;
	/* (a skip key held is one request, not one a tick) */
	if (request == _coop_pause_request_skip && pause_requests.request == request && pause_requests.ticks_left > 0)
		return TRUE;
	pause_requests.request = (byte)request;
	pause_requests.sequence++;
	pause_requests.ticks_left = PAUSE_REQUEST_REPEAT_TICKS;
	return TRUE;
}

/* (a client's skip key asks the host while the host offers a skip) */
boolean network_coop_skip_offered(
	void)
{
	return coop_client() && skip_vote.offered && coop_presentation.cinematic_started;
}

/* the skip key pressed: the host's skips (host_count_skip_votes), a
client's asks the host to (network_coop_pause_request) */
boolean network_coop_vote_skip(
	void)
{
	if (!coop_host() && !coop_client())
		return FALSE;
	if (coop_host())
		skip_vote.voted = TRUE;
	else if (network_coop_skip_offered())
		network_coop_pause_request(_coop_pause_request_skip);
	return TRUE;
}

/* A checkpoint holds gameplay players, but the session roster and the machine
table live outside it. Keep the host's current membership when loading an older
checkpoint: a departed player must not come back, nor a late joiner disappear.
This runs before the saved-game camera and input caches are rebuilt. */
void network_coop_restore_players(void)
{
	struct network_game *game;
	struct data_iterator iterator;
	struct player_datum *player;
	short machine, local;
	long slot;

	if (!coop_host())
		return;
	game = network_game_get_game();
	if (!game || !player_data || !player_data->valid)
		return;
	for (local = 0; local < MAXIMUM_LOCAL_PLAYERS; local++)
		local_player_set_player_index(local, NONE);
	for (machine = 0; machine < HALO_PORT_MAXIMUM_NETWORK_MACHINES; machine++)
		csmemset(machine_get_player_list(machine), NONE, MAXIMUM_LOCAL_PLAYERS * sizeof(long));

	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		struct network_player *member;
		long unit_index;

		slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		member = slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS ? &game->players[slot] : NULL;
		if (network_player_is_valid(member) && member->player_list_index == slot &&
			member->machine_index == player->network_player_data.machine_index &&
			member->controller_index == player->network_player_data.controller_index)
		{
			player->network_player_data = *member;
			csmemcpy(player->name, member->name, sizeof(player->name));
			player->quit_out_of_game = FALSE;
			player->quit_out_of_game_time = NONE;
			machine_get_player_list(member->machine_index)[member->controller_index] = iterator.datum_index;
			if (network_game_player_is_local(member))
				local_player_set_player_index(member->controller_index, iterator.datum_index);
		}
		else
		{
			/* Retain a quit datum until its slot is reused, as a normal leave
			does. network_game_spawn_player then forgets all its object owners. */
			unit_index = player->unit_index;
			network_player_detach_unit(iterator.datum_index);
			if (unit_index != NONE)
				object_delete(unit_index);
			player->quit_out_of_game = TRUE;
			player->quit_out_of_game_time = NONE;
		}
	}
	for (slot = 0; slot < HALO_PORT_MAXIMUM_NETWORK_PLAYERS; slot++)
	{
		struct network_player *member = &game->players[slot];
		long player_index;

		if (!network_player_is_valid(member) || member->player_list_index != slot)
			continue;
		player = distributed_player((short)slot);
		if (player && !player->quit_out_of_game)
			continue;
		if (!network_game_spawn_player(member))
		{
			error(_error_silent, "co-op: could not restore current player %ld", slot);
			continue;
		}
		player_index = distributed_player_from_byte((byte)slot);
		if (network_game_player_is_local(member))
			local_player_set_player_index(member->controller_index, player_index);
	}
}

/* Retire queued actions and client playback from the discarded world. Keep
the host's comparison baselines: treating a restored device as newly loaded
would suppress the state clients need. Checkpoint and session metadata stay. */
void network_coop_reset_recovery(void)
{
	if (coop_client())
	{
		client_stop_script_sounds();
		client_cinematic_end();
		client_host_camera_set(FALSE);
	}
	csmemset(&coop_presentation, 0, sizeof(coop_presentation));
	coop_presentation.camera_object_index = NONE;
	coop_presentation.first_person_unit_index = NONE;
	coop_presentation.view_latest.object_index = NONE;
	coop_presentation.view_previous.object_index = NONE;
	csmemset(&coop_events, 0, sizeof(coop_events));
	client_pending_events.count = 0;
	host_looping_sound_stop_count = 0;
	csmemset(&client_devices, 0, sizeof(client_devices));
	csmemset(client_names_differing, 0, sizeof(client_names_differing));
	csmemset(&host_resend, 0, sizeof(host_resend));
	csmemset(host_player_structure_bsps, NONE, sizeof(host_player_structure_bsps));
	skip_vote_clear();
}

/* The host reverted its game state, clock included. The clock is
put back, since clients and the netcode expect it to only go forward, and
the script threads' wake times move by the same amount so they still wake
when they would have. The revert also renumbered the input queues from the
old clock (update_queues_reset_and_fill_with_lies); they are renumbered
from the restored one, or no tick would run until they caught up. And the
revert is stamped with the restored time, since the script's game_reverted
compares the stamp with the clock: otherwise it would play the cinematic
it was meant to skip. */
void network_coop_reverted(
	long now)
{
	long ticks;

	if (!coop_host())
		return;
	ticks = now - game_time_get();
	if (ticks > 0)
	{
		game_time_set_distributed(now);
		update_queues_reset_and_fill_with_lies();
		game_state_port_restamp_revert_time();
		hs_runtime_port_shift_sleep_times(ticks);
	}
	/* (the dropships' riders kept are of the game state reverted from) */
	coop_enemies_reset();
	network_distributed_reverted();
	host_settling.from = game_time_get();
	host_settling.until = host_settling.from + REVERT_RELIABLE_TICKS;
	error(_error_silent, "co-op: reverted %ld ticks, clock kept at %ld", ticks, now);
	event_new(_coop_event_reverted);
}

/* host: a client's player earned an achievement (achievements.c): sent to
the clients on the reliable stream at once, which carries it even as the
level ends; the machine whose player it is logs it */
void network_coop_host_send_achievement(
	long player_index,
	short achievement)
{
	struct distributed_coop_events_message message;

	if (!coop_host())
		return;
	csmemset(&message.events[0], 0, sizeof(message.events[0]));
	message.events[0].kind = _coop_event_achievement;
	message.events[0].value = achievement;
	message.events[0].target = player_index;
	message.events[0].object_index = NONE;
	message.events[0].tag_index = NONE;
	message.events[0].definition_index = NONE;
	message.events[0].name_index = NONE;
	distributed_send(&message, _distributed_message_coop_events, 1,
		(word)(sizeof(struct distributed_message_header) + sizeof(message.events[0])),
		_distributed_to_clients_reliably);
	error(_error_silent, "co-op: achievement %d to the clients for player %08lx", achievement, player_index);
}

/* host: whether it reverted lately, so that its events and inventories go
on the reliable stream (REVERT_RELIABLE_TICKS) */
boolean network_coop_host_settling(
	void)
{
	long now = game_time_get();

	return coop_host() && host_settling.from != NONE && now >= host_settling.from && now < host_settling.until;
}

void network_coop_skip_done(
	void)
{
	if (!coop_host())
		return;
	skip_vote_clear();
	skip_vote.requested = FALSE;
	skip_vote.cooldown_until = game_time_get() + SKIP_COOLDOWN_TICKS;
}

/* host, after each tick */
/* host, each tick: whether the players have had their controls, out of any
cutscene, for COOP_OPENING_CONTROL_TICKS: the level's opening is over */
static void coop_opening_update(
	void)
{
	if (coop_opening.control_given)
		return;
	if (player_input_enabled() && !cinematic_in_progress() && !*director_camera_scripted)
		coop_opening.control_given = ++coop_opening.control_ticks >= COOP_OPENING_CONTROL_TICKS;
	else
		coop_opening.control_ticks = 0;
}

long network_coop_client_played_time(
	void)
{
	return coop_client() && coop_presentation.playing ? coop_presentation.played_time : NONE;
}

boolean network_coop_client_cutscene(
	void)
{
	return coop_client() && (coop_presentation.view_active || coop_presentation.cinematic_started);
}

boolean network_coop_opening_camera(
	void)
{
	if (!coop_host() || coop_opening.camera_set || coop_opening.control_given)
		return FALSE;
	coop_opening.camera_set = TRUE;
	return TRUE;
}

/* (trace, in debug.txt: through a cutscene, or while the players' controls
or camera are taken, every SCENE_TRACE_TICKS: the camera, each player's unit
and seat, and the vehicles nearest the camera; and every player's unit and
seat as they change, any time. Host and client both, by the host's clock) */
#define SCENE_TRACE_TICKS 15
#define SCENE_TRACE_VEHICLES 3
#define SCENE_TRACE_VEHICLE_DISTANCE 60.0f
/* ... and the cutscene's characters nearest it (units no player's), and the
scenery a script animates */
#define SCENE_TRACE_CHARACTERS 4
#define SCENE_TRACE_CHARACTER_DISTANCE 40.0f
#define SCENE_TRACE_SCENERY 3
#define SCENE_TRACE_ITEMS 3
#define SCENE_TRACE_SCENERY_DISTANCE 120.0f
#define SCENE_TRACE_MOST 4

/* (trace) the objects of the mask nearest the point, within the distance,
nearest first, at most count (SCENE_TRACE_MOST); characters: units no
player's; scenery: those a script animates */
static short coop_trace_nearest(
	real_point3d const *point,
	unsigned long mask,
	real distance,
	short count,
	long *nearest)
{
	real distances[SCENE_TRACE_MOST];
	struct object_iterator objects;
	struct object_datum *object;
	short index, found = 0;

	count = MIN(count, SCENE_TRACE_MOST);
	for (index = 0; index < count; index++)
	{
		nearest[index] = NONE;
		distances[index] = distance * distance;
	}
	object_iterator_new(&objects, mask, 0);
	while ((object = object_iterator_next(&objects)) != NULL)
	{
		real squared = distance_squared3d(point, &object->object.position);
		short slot;

		if (TEST_FLAG(_object_mask_unit, object->object.type) && ((struct unit_datum *)object)->unit.player_index != NONE)
			continue;
		if (object->object.type == _object_type_scenery && !TEST_FLAG(((struct scenery_datum *)object)->flags, 0))
			continue;
		for (slot = 0; slot < count && squared >= distances[slot]; slot++)
			;
		if (slot == count)
			continue;
		for (index = count - 1; index > slot; index--)
		{
			nearest[index] = nearest[index - 1];
			distances[index] = distances[index - 1];
		}
		nearest[slot] = objects.index;
		distances[slot] = squared;
	}
	for (index = 0; index < count && nearest[index] != NONE; index++)
		found++;
	return found;
}

/* every unit's weapon in hand as it changes, each tick of a scene: a
client's late against the host's tick (its played tick) shows how late */
static void coop_trace_held(
	char const *who,
	long time)
{
	static long held_units[MAXIMUM_TRACKED_OBJECTS];
	static long held_weapons[MAXIMUM_TRACKED_OBJECTS];
	static boolean held_shown[MAXIMUM_TRACKED_OBJECTS];
	static boolean held_any;
	struct object_iterator iterator;
	struct unit_datum *unit;

	if (!held_any)
	{
		csmemset(held_units, NONE, sizeof(held_units));
		csmemset(held_weapons, NONE, sizeof(held_weapons));
		held_any = TRUE;
	}
	object_iterator_new(&iterator, _object_mask_unit, 0);
	while ((unit = (struct unit_datum *)object_iterator_next(&iterator)) != NULL)
	{
		long absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.index);
		short slot = unit->unit.current_weapon_index;
		long weapon_index = slot >= 0 && slot < MAXIMUM_WEAPONS_PER_UNIT ? unit->unit.weapon_object_indices[slot] : NONE;
		struct object_datum *weapon = weapon_index != NONE ? object_try_and_get(weapon_index) : NULL;
		boolean shown = weapon && !TEST_FLAG(weapon->object.flags, _object_invisible_bit);
		boolean known;

		if (absolute_index < 0 || absolute_index >= MAXIMUM_TRACKED_OBJECTS)
			continue;
		known = held_units[absolute_index] == iterator.index;
		if (known && held_weapons[absolute_index] == weapon_index && held_shown[absolute_index] == shown)
			continue;
		held_units[absolute_index] = iterator.index;
		held_weapons[absolute_index] = weapon_index;
		held_shown[absolute_index] = shown;
		if (!known && weapon_index == NONE)
			continue;
		error(_error_silent, "co-op held (%s) %ld: %s %s %ld has %s %ld in hand%s", who, time,
			unit->unit.player_index != NONE ? "player's" : "character", coop_trace_tag(iterator.index), iterator.index,
			coop_trace_tag(weapon_index), weapon_index, weapon_index == NONE ? "" : shown ? ", shown" : ", hidden");
	}
}

static void coop_trace_scene(
	boolean host)
{
	static long traced_units[MAXIMUM_TRACKED_PLAYERS];
	static long traced_parents[MAXIMUM_TRACKED_PLAYERS];
	static short traced_seats[MAXIMUM_TRACKED_PLAYERS];
	static boolean traced_any;
	char const *who = host ? "host" : "client";
	long time = host ? game_time_get() : coop_presentation.played_time;
	struct data_iterator iterator;
	struct player_datum *player;
	boolean scene;

	if (!traced_any)
	{
		csmemset(traced_units, NONE, sizeof(traced_units));
		csmemset(traced_parents, NONE, sizeof(traced_parents));
		csmemset(traced_seats, NONE, sizeof(traced_seats));
		traced_any = TRUE;
	}
	/* every player's unit and seat, as they change */
	data_iterator_new(&iterator, player_data);
	while ((player = data_iterator_next(&iterator)) != NULL)
	{
		short absolute_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(iterator.datum_index);
		struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(player->unit_index,
			_object_mask_unit);
		long parent = unit ? unit->object.parent_object_index : NONE;
		short seat = unit ? unit->unit.parent_seat_index : NONE;

		if (absolute_index < 0 || absolute_index >= MAXIMUM_TRACKED_PLAYERS)
			continue;
		if (traced_units[absolute_index] == player->unit_index && traced_parents[absolute_index] == parent &&
			traced_seats[absolute_index] == seat)
		{
			continue;
		}
		traced_units[absolute_index] = player->unit_index;
		traced_parents[absolute_index] = parent;
		traced_seats[absolute_index] = seat;
		if (!unit)
		{
			error(_error_silent, "co-op scene (%s) %ld: player %d%s has no unit", who, time, absolute_index,
				player->local_player_index != NONE ? " (here)" : "");
			continue;
		}
		error(_error_silent, "co-op scene (%s) %ld: player %d%s is %s %ld at %.2f %.2f %.2f, %s %s seat %d, "
			"animation state %d", who, time, absolute_index, player->local_player_index != NONE ? " (here)" : "",
			coop_trace_tag(player->unit_index), player->unit_index, unit->object.position.x, unit->object.position.y,
			unit->object.position.z, parent != NONE ? "in" : "on foot", coop_trace_tag(parent), seat,
			unit->unit.animation.state);
	}
	scene = host ? (cinematic_in_progress() || !player_input_enabled() || !player_control_port_camera_control_enabled()) :
		(coop_presentation.cinematic_started || !player_input_enabled() || !player_control_port_camera_control_enabled());
	if (scene)
		coop_trace_held(who, time);
	if (!scene || time % SCENE_TRACE_TICKS)
		return;
	{
		struct observer_result const *observer = observer_get_camera(0);
		real_point3d camera;
		real_vector3d forward;
		long nearest[SCENE_TRACE_VEHICLES];
		real distances[SCENE_TRACE_VEHICLES];
		struct object_iterator objects;
		struct object_datum *object;
		short index;

		if (!host && coop_presentation.view_active)
		{
			camera = coop_presentation.view_latest.position;
			forward = coop_presentation.view_latest.forward;
		}
		else if (observer)
		{
			camera = observer->position;
			forward = observer->forward;
		}
		else
			return;
		error(_error_silent, "co-op scene (%s) %ld: camera at %.2f %.2f %.2f looking %.2f %.2f %.2f%s", who, time,
			camera.x, camera.y, camera.z, forward.i, forward.j, forward.k,
			host ? "" : coop_presentation.view_active ? " (the host's)" : " (its own)");
		for (index = 0; index < SCENE_TRACE_VEHICLES; index++)
		{
			nearest[index] = NONE;
			distances[index] = SCENE_TRACE_VEHICLE_DISTANCE * SCENE_TRACE_VEHICLE_DISTANCE;
		}
		object_iterator_new(&objects, _object_mask_vehicle, 0);
		while ((object = object_iterator_next(&objects)) != NULL)
		{
			real distance = distance_squared3d(&camera, &object->object.position);
			short slot;

			for (slot = 0; slot < SCENE_TRACE_VEHICLES && distance >= distances[slot]; slot++)
				;
			if (slot == SCENE_TRACE_VEHICLES)
				continue;
			for (index = SCENE_TRACE_VEHICLES - 1; index > slot; index--)
			{
				nearest[index] = nearest[index - 1];
				distances[index] = distances[index - 1];
			}
			nearest[slot] = objects.index;
			distances[slot] = distance;
		}
		for (index = 0; index < SCENE_TRACE_VEHICLES && nearest[index] != NONE; index++)
		{
			struct unit_datum *vehicle = (struct unit_datum *)object_get(nearest[index]);

			error(_error_silent, "co-op scene (%s) %ld: near the camera %s %ld at %.2f %.2f %.2f facing %.2f %.2f %.2f, "
				"moving %.2f %.2f %.2f; driver %s, animation state %d, colors %.2f %.2f %.2f / %.2f %.2f %.2f, "
				"shader permutation %d, region permutations %d %d %d %d, variant %d", who, time,
				coop_trace_tag(nearest[index]), nearest[index],
				vehicle->object.position.x, vehicle->object.position.y, vehicle->object.position.z, vehicle->object.forward.i,
				vehicle->object.forward.j, vehicle->object.forward.k, vehicle->object.translational_velocity.i,
				vehicle->object.translational_velocity.j, vehicle->object.translational_velocity.k,
				coop_trace_tag(vehicle->unit.driver_object_index), vehicle->unit.animation.state,
				vehicle->object.outgoing_change_colors[0].red, vehicle->object.outgoing_change_colors[0].green,
				vehicle->object.outgoing_change_colors[0].blue, vehicle->object.outgoing_change_colors[1].red,
				vehicle->object.outgoing_change_colors[1].green, vehicle->object.outgoing_change_colors[1].blue,
				vehicle->object.forced_shader_permutation_index, vehicle->object.region_permutations[0],
				vehicle->object.region_permutations[1], vehicle->object.region_permutations[2],
				vehicle->object.region_permutations[3], vehicle->object.variant_number);
		}
		/* the characters: where, playing what, held still or hidden */
		{
			long characters[SCENE_TRACE_MOST];
			short count = coop_trace_nearest(&camera, _object_mask_biped, SCENE_TRACE_CHARACTER_DISTANCE,
				SCENE_TRACE_CHARACTERS, characters);

			for (index = 0; index < count; index++)
			{
				struct unit_datum *unit = (struct unit_datum *)object_get(characters[index]);
				struct render_lighting lighting;

				/* how it is lit: the level's light where it stands, and the
				lights near it (a flashlight, an effect's, a device's) */
				csmemset(&lighting, 0, sizeof(lighting));
				lights_prepare_for_object_static(characters[index], &lighting);
				lights_prepare_for_object_dynamic(characters[index], &lighting);
				error(_error_silent, "co-op scene (%s) %ld: character %ld lit ambient %.2f %.2f %.2f, %d distant (first %.2f %.2f %.2f), "
					"%d point lights, its light %s", who, time, characters[index], lighting.ambient_color.red,
					lighting.ambient_color.green, lighting.ambient_color.blue, lighting.distant_light_count,
					lighting.distant_light_count > 0 ? lighting.distant_lights[0].color.red : 0.0f,
					lighting.distant_light_count > 0 ? lighting.distant_lights[0].color.green : 0.0f,
					lighting.distant_light_count > 0 ? lighting.distant_lights[0].color.blue : 0.0f,
					lighting.point_light_count, TEST_FLAG(unit->unit.flags, _unit_integrated_light_on_bit) ? "on" : "off");

				error(_error_silent, "co-op scene (%s) %ld: character %s (%s) %ld at %.2f %.2f %.2f facing %.2f %.2f %.2f, "
					"moving %.2f %.2f %.2f; %s %s seat %d; animation state %d, graph %s animation %d frame %d; "
					"emotion %d animation %d, stance %d; %s%s%s%s%s%s",
					who, time, coop_trace_object_name(characters[index]), coop_trace_tag(characters[index]), characters[index],
					unit->object.position.x,
					unit->object.position.y, unit->object.position.z, unit->object.forward.i, unit->object.forward.j,
					unit->object.forward.k, unit->object.translational_velocity.i, unit->object.translational_velocity.j,
					unit->object.translational_velocity.k, unit->object.parent_object_index != NONE ? "in" : "on foot",
					coop_trace_tag(unit->object.parent_object_index), unit->unit.parent_seat_index, unit->unit.animation.state,
					coop_trace_tag_name(unit->object.animation.animation_graph_index), unit->object.animation.state.index,
					unit->object.animation.state.frame_index, unit->unit.animation.emotion_index,
					unit->unit.override_emotion_animation_index, unit->unit.magic_seat_index,
					TEST_FLAG(unit->unit.flags, _unit_suspended_bit) ? "suspended" : "free",
					TEST_FLAG(unit->unit.flags, _unit_cannot_blink_bit) ? ", no blinking" : "",
					TEST_FLAG(unit->object.flags, _object_invisible_bit) ? ", invisible" : "",
					TEST_FLAG(unit->object.flags, _object_connected_to_map_bit) ? "" : ", not in the map",
					TEST_FLAG(unit->object.damage_flags, _object_dead_bit) ? ", dead" : "",
					unit->unit.actor_index != NONE ? ", an actor's" : "");
			}
		}
		/* the items: on what, shown or hidden */
		{
			long items[SCENE_TRACE_MOST];
			short count = coop_trace_nearest(&camera, _object_mask_item, SCENE_TRACE_CHARACTER_DISTANCE,
				SCENE_TRACE_ITEMS, items);

			for (index = 0; index < count; index++)
			{
				struct object_datum *item = object_get(items[index]);

				error(_error_silent, "co-op scene (%s) %ld: item %s (%s) %ld at %.2f %.2f %.2f on %s%s%s", who, time,
					coop_trace_object_name(items[index]), coop_trace_tag(items[index]), items[index], item->object.position.x,
					item->object.position.y, item->object.position.z, coop_trace_tag(item->object.parent_object_index),
					TEST_FLAG(item->object.flags, _object_invisible_bit) ? ", invisible" : "",
					TEST_FLAG(item->object.flags, _object_connected_to_map_bit) || item->object.parent_object_index != NONE ?
					"" : ", not in the map");
			}
		}
		/* the scenery the scripts animate: its animation and frame */
		{
			long scenery[SCENE_TRACE_MOST];
			short count = coop_trace_nearest(&camera, _object_mask_scenery, SCENE_TRACE_SCENERY_DISTANCE,
				SCENE_TRACE_SCENERY, scenery);

			for (index = 0; index < count; index++)
			{
				struct object_datum *prop = object_get(scenery[index]);

				error(_error_silent, "co-op scene (%s) %ld: scenery %s (%s) %ld at %.2f %.2f %.2f, graph %s animation %d frame %d%s",
					who, time, coop_trace_object_name(scenery[index]), coop_trace_tag(scenery[index]), scenery[index],
					prop->object.position.x,
					prop->object.position.y, prop->object.position.z,
					coop_trace_tag_name(prop->object.animation.animation_graph_index), prop->object.animation.state.index,
					prop->object.animation.state.frame_index,
					TEST_FLAG(prop->object.flags, _object_invisible_bit) ? ", invisible" : "");
			}
		}
	}
}

void network_coop_host_tick(
	void)
{
	struct distributed_coop_presentation_message message;

	if (!coop_game())
		return;
	coop_opening_update();
	coop_trace_scene(TRUE);
	host_resend_update();
	players_vitality_keep();
	host_friendly_fire_update();
	coop_enemies_update();
	coop_pickups_update();
	coop_vehicles_update();
	host_count_skip_votes();
	host_presentation(&message.presentation);
	send_to_clients(&message, _distributed_message_coop_presentation, 1, sizeof(message.presentation));
	host_send_device_groups();
	host_send_object_names();
	host_send_object_transforms();
	host_send_device_states();
	host_send_object_looks();
	host_resync_unit_animations();
	host_resync_scenery_animations();
	host_send_reflection_tint();
	host_send_screen_effect();
	host_send_attachments();
	host_send_looping_sounds();
	host_send_hud_state();
	host_send_broken_surfaces();
	host_send_events();
}

/* client, after each tick */
void network_coop_client_tick(
	void)
{
	/* (a multiplayer game's input and camera are its own) */
	if (!coop_client())
		return;
	client_play_presentation();
	client_play_held_events();
	/* (the objects' and actors' states of the ticks played: with the camera) */
	network_distributed_play_held_states();
	coop_trace_scene(FALSE);
	players_vitality_keep();
	if (game_time_get() - coop_presentation.heard_time > PRESENTATION_SILENCE_TICKS)
	{
		client_play_pending_events(TRUE);
		client_cinematic_end();
		client_host_camera_set(FALSE);
		player_input_enable(TRUE);
		scripted_player_control_set_camera_control(TRUE);
	}
	/* (its skip key asks the host by a pause request, below: no vote) */
	skip_vote.voted = FALSE;
	/* its pause menu's request, to the host */
	if (pause_requests.ticks_left > 0)
	{
		struct distributed_coop_skip_vote_message message;

		csmemset(&message.vote, 0, sizeof(message.vote));
		message.vote.request = pause_requests.request;
		message.vote.sequence = pause_requests.sequence;
		distributed_send(&message, _distributed_message_coop_skip_vote, 1, (word)sizeof(message), _distributed_to_host);
		pause_requests.ticks_left--;
	}
}

word network_coop_presentation_entry_size(
	void)
{
	return sizeof(struct distributed_coop_presentation);
}

word network_coop_event_entry_size(
	void)
{
	return sizeof(struct distributed_coop_event);
}

word network_coop_device_group_entry_size(
	void)
{
	return sizeof(struct distributed_coop_device_group);
}

void network_coop_note_player_structure_bsp(
	short player_index,
	short structure_bsp_index)
{
	if (player_index >= 0 && player_index < MAXIMUM_TRACKED_PLAYERS)
		host_player_structure_bsps[player_index] = structure_bsp_index;
}

boolean network_coop_player_has_structure_bsp(
	long player_index)
{
	struct player_datum *player;

	if (!network_coop_active())
		return TRUE;
	/* (no player, or none of the tracked: whose BSP is not known, which
	does not keep their predictions out) */
	player = player_index != NONE ? player_try_and_get(player_index) : NULL;
	if (!player || DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index) >= MAXIMUM_TRACKED_PLAYERS)
		return TRUE;
	return player->local_player_index != NONE ||
		host_player_structure_bsps[DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index)] == global_structure_bsp_index_get();
}

word network_coop_device_state_entry_size(
	void)
{
	return sizeof(struct distributed_coop_device_state);
}

/* client: its devices where the host's are (DEVICE_POSITION_TOLERANCE) */
void network_coop_handle_device_states(
	void const *entries,
	short count)
{
	struct distributed_coop_device_state const *states = entries;
	short index;

	if (!coop_client())
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_coop_device_state const *state = &states[index];
		long device_index = object_find(state->name_index, state->object_index, state->definition_index,
			_object_mask_device);
		struct device_datum *device;
		real difference;

		if (device_index == NONE || !distributed_real_valid(state->position) || !distributed_real_valid(state->power))
			continue;
		device = object_get_and_verify_type(device_index, _object_mask_device);
		difference = device->device.position - state->position;
		if (difference < 0.0f)
			difference = -difference;
		device_port_set_state(device_index, state->power,
			(!state->moving && difference > 0.001f) || difference > DEVICE_POSITION_TOLERANCE, state->position);
	}
}

word network_coop_object_transform_entry_size(
	void)
{
	return sizeof(struct distributed_coop_object_transform);
}

void network_coop_handle_object_transforms(
	void const *entries,
	short count)
{
	struct distributed_coop_object_transform const *transforms = entries;
	short index;

	if (!coop_client())
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_coop_object_transform const *transform = &transforms[index];
		long object_index = object_find(transform->name_index, transform->object_index, transform->definition_index,
			COOP_MOVED_OBJECTS);
		real_vector3d forward, up;

		if (object_index == NONE || object_get(object_index)->object.parent_object_index != NONE)
			continue;
		distributed_vector_unpack(&transform->forward, DISTRIBUTED_UNIT_SCALE, &forward);
		distributed_vector_unpack(&transform->up, DISTRIBUTED_UNIT_SCALE, &up);
		if (distributed_point_valid(&transform->position, UNIT_WORLD_BOUND) && distributed_axes_make_valid(&forward, &up))
		{
			real_point3d before = object_get(object_index)->object.position;
			real_vector3d before_forward = object_get(object_index)->object.forward;
			real_vector3d before_up = object_get(object_index)->object.up;

			network_objects_set_position(object_index, &transform->position, &forward, &up);
			network_objects_vehicle_written(object_index, &before, &before_forward, &before_up, _network_vehicle_write_coop);
		}
	}
}

word network_coop_object_look_entry_size(
	void)
{
	return sizeof(struct distributed_coop_object_look);
}

/* client: whether one of this machine's players rides the vehicle */
static boolean client_vehicle_ridden_here(
	long vehicle_index)
{
	long child_index = object_get(vehicle_index)->object.first_child_object_index;

	while (child_index != NONE)
	{
		struct object_datum *child = object_get(child_index);

		if (TEST_FLAG(_object_mask_unit, child->object.type))
		{
			struct unit_datum *rider = (struct unit_datum *)child;
			struct player_datum *player = rider->unit.player_index != NONE ? player_try_and_get(rider->unit.player_index) : NULL;

			if (player && player->local_player_index != NONE)
				return TRUE;
		}
		child_index = child->object.next_object_index;
	}
	return FALSE;
}

/* client: the function inputs of the vehicles the host's scripts fly, as
the host's are (network_coop_object_function_values) */
static void client_set_function_values(
	long object_index,
	byte const *values)
{
	short index;

	for (index = 0; index < client_function_values.count; index++)
	{
		if (client_function_values.object_indices[index] == object_index)
			break;
	}
	if (!values)
	{
		if (index < client_function_values.count)
		{
			client_function_values.count--;
			client_function_values.object_indices[index] = client_function_values.object_indices[client_function_values.count];
			csmemcpy(client_function_values.values[index], client_function_values.values[client_function_values.count],
				sizeof(client_function_values.values[0]));
		}
		return;
	}
	if (index == client_function_values.count)
	{
		if (client_function_values.count == MAXIMUM_HOST_FUNCTION_VALUES)
			return;
		client_function_values.count++;
		client_function_values.object_indices[index] = object_index;
	}
	csmemcpy(client_function_values.values[index], values, sizeof(client_function_values.values[0]));
}

/* whether the vehicle's function inputs are the host's (it was flown) */
static boolean client_function_values_held(
	long object_index)
{
	short index;

	for (index = 0; index < client_function_values.count; index++)
	{
		if (client_function_values.object_indices[index] == object_index)
			return TRUE;
	}
	return FALSE;
}

boolean network_coop_object_function_values(
	long object_index,
	real *values)
{
	short index;

	if (!coop_client())
		return FALSE;
	for (index = 0; index < client_function_values.count; index++)
	{
		if (client_function_values.object_indices[index] == object_index)
		{
			short function;

			for (function = 0; function < NUMBER_OF_INCOMING_OBJECT_FUNCTIONS; function++)
				values[function] = (real)client_function_values.values[index][function] / 255.0f;
			return TRUE;
		}
	}
	return FALSE;
}

/* client: a cutscene character as the host's scripts set it (the look's
character fields): in the vehicle seat they put it in or on foot, its face
and stance, its blinking and aim. Its copy here is no player's or actor's
either (a client makes no actors), so nothing else sets these. */
static void client_apply_character_look(
	long object_index,
	struct unit_datum *unit,
	struct distributed_coop_object_look const *look)
{
	long graph_index = unit->object.animation.animation_graph_index;
	boolean seated = unit->object.parent_object_index != NONE && unit->unit.parent_seat_index != NONE;

	SET_FLAG(unit->unit.flags, _unit_cannot_blink_bit, (look->pad & UNIT_LOOK_CANNOT_BLINK) != 0);
	SET_FLAG(unit->unit.flags, _unit_aim_without_turning_bit, (look->pad & UNIT_LOOK_AIM_WITHOUT_TURNING) != 0);
	/* (as unit_set_emotion: the frame of its seat's emotions, eased to) */
	if (unit->unit.animation.emotion_index != look->emotion_index)
		unit_set_emotion(object_index, (word)(short)look->emotion_index);
	/* (an animation its graph has, or none) */
	if (look->emotion_animation_index == NONE || (graph_index != NONE && look->emotion_animation_index >= 0 &&
		look->emotion_animation_index < animation_graph_definition_get(graph_index)->animations.count))
	{
		unit->unit.override_emotion_animation_index = look->emotion_animation_index;
	}
	if (look->magic_seat_index == NONE ||
		(look->magic_seat_index >= 0 && look->magic_seat_index < NUMBER_OF_UNIT_BASE_SEATS))
	{
		unit->unit.magic_seat_index = look->magic_seat_index;
	}
	/* the base animation the host's chose, from its start (as the host's
	started it as this look was sent) */
	if (look->animation_index != NONE && unit->object.animation.state.index != look->animation_index)
		unit_port_set_base_animation(object_index, unit->object.animation.animation_graph_index, look->animation_index);
	/* in the host's seat (a10's crewmen in their chairs), or out of one */
	if (look->vehicle_index != NONE ? !seated || unit->object.parent_object_index != look->vehicle_index ||
		unit->unit.parent_seat_index != look->seat_index : seated)
	{
		error(_error_silent, "co-op character (client): %s %ld into %s seat %d as the host's (here %s seat %d)",
			coop_trace_tag(object_index), object_index, coop_trace_tag(look->vehicle_index), look->seat_index,
			coop_trace_tag(seated ? unit->object.parent_object_index : NONE), seated ? unit->unit.parent_seat_index : NONE);
		network_objects_set_seat(object_index, look->vehicle_index, look->seat_index);
	}
}

void network_coop_handle_object_looks(
	void const *entries,
	short count)
{
	struct distributed_coop_object_look const *looks = entries;
	short index;

	if (!coop_client())
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_coop_object_look const *look = &looks[index];
		long object_index = object_find(look->name_index, look->object_index, look->definition_index, _object_mask_all);
		struct object_datum *object = object_index != NONE ? object_get(object_index) : NULL;
		long model_index = object ? object_definition_get(object->definition_index)->object.model.index : NONE;
		struct model *model = model_index != NONE ? model_definition_get(model_index) : NULL;
		short region_index;
		short hatches;
		boolean powered;

		if (!object)
			continue;
		/* only a permutation its model has, or none */
		for (region_index = 0; model && region_index < model->regions.count &&
			region_index < MAXIMUM_REGIONS_PER_OBJECT; region_index++)
		{
			byte permutation_index = look->region_permutations[region_index];

			if (permutation_index == (byte)NONE ||
				permutation_index < TAG_BLOCK_GET_ELEMENT(&model->regions, region_index, struct model_region)->permutations.count)
			{
				object->object.region_permutations[region_index] = permutation_index;
			}
		}
		if (distributed_real_valid(look->scale) && look->scale > 0.0f && look->scale < 100.0f &&
			look->scale != object->object.scale)
		{
			objects_scripting_set_scale(object_index, look->scale, 0);
		}
		/* (a vehicle's hatches as the host's are, unless this machine's player
		rides it, whose entering and leaving open and shut them here first:
		opened where the host's is not, shut; shut where the host's is open,
		opened. Each unit_open or unit_close plays it again, so only on a
		difference) */
		hatches = (short)(look->pad & UNIT_LOOK_HATCHES_MASK);
		powered = (look->pad & UNIT_LOOK_POWERED) != 0;
		/* (port) a cutscene character as the host's scripts set it */
		if (look->pad & UNIT_LOOK_CHARACTER)
		{
			struct unit_datum *character = (struct unit_datum *)object_try_and_get_and_verify_type(object_index,
				_object_mask_biped);

			if (character && character->unit.player_index == NONE)
				client_apply_character_look(object_index, character, look);
		}
		/* (port) held still as the host's scripts hold the host's
		(unit_suspended), a unit no player's: as units.c's
		unit_scripting_suspended, without its players' followers */
		{
			struct unit_datum *unit = (struct unit_datum *)object_try_and_get_and_verify_type(object_index,
				_object_mask_unit);
			boolean suspended = (look->pad & UNIT_LOOK_SUSPENDED) != 0;

			if (unit && unit->unit.player_index == NONE &&
				TEST_FLAG(unit->unit.flags, _unit_suspended_bit) != suspended)
			{
				error(_error_silent, "co-op: %s %ld %s as the host's", coop_trace_tag(object_index), object_index,
					suspended ? "held still (suspended)" : "let go (no longer suspended)");
				SET_FLAG(unit->unit.flags, _unit_suspended_bit, suspended);
				if (suspended)
				{
					unit->object.translational_velocity = *global_zero_vector3d;
					if (unit->object.type == _object_type_biped)
						SET_FLAG(((struct biped_datum *)unit)->biped.flags, _biped_airborne_bit, FALSE);
				}
			}
		}
		if (((hatches >= UNIT_HATCHES_OPEN && hatches <= UNIT_HATCHES_IDLE) || powered) &&
			object_try_and_get_and_verify_type(object_index, _object_mask_vehicle))
		{
			struct unit_datum *vehicle = unit_get(object_index);
			short state = vehicle->unit.animation.state;
			boolean ridden = client_vehicle_ridden_here(object_index);

			/* (trace: each vehicle's hatches the host has and this copy's state,
			as they change) */
			{
				static long traced_objects[16];
				static short traced_values[16];
				short slot = (short)(DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index) & 15);
				short value = (short)(hatches * 1000 + state * 4 + powered * 2 + ridden);

				if (traced_objects[slot] != object_index || traced_values[slot] != value)
				{
					traced_objects[slot] = object_index;
					traced_values[slot] = value;
					error(_error_silent, "co-op hatches (client): %s %ld host %d (1 open, 2 closed, 3 neither)%s, "
						"here state %d (opening %d, closing %d, custom %d)%s", coop_trace_tag(object_index), object_index,
						hatches, powered ? ", powered" : "", state, _unit_state_opening, _unit_state_closing,
						_unit_state_user_animation, ridden ? ", ridden here: left be" : "");
				}
			}
			if (ridden)
				continue;

			/* (port) powered as the host's: a vehicle a recording flies on the
			host is actively controlled there and its seats power up (units.c's
			seat power); its copy here is moved by the host's states, so is
			marked so here. Only the flag: the recording's controls are the
			host's, and it is cleared again as the host's is. */
			SET_FLAG(vehicle->unit.flags, _unit_actively_controlled_bit,
				powered && !TEST_FLAG(vehicle->object.damage_flags, _object_dead_bit));
			/* (kept active as the host's: recording_play keeps its unit from
			deactivating, recorded_animations.c; this copy, played no
			recording, deactivated outside the level (The Maw's Banshee, out
			in space) and was never updated: its canopy never closed, its
			seats never powered, its canards never turned red) */
			if (powered && TEST_FLAG(object_header_get(object_index)->flags, _object_header_automatically_deactivate_bit))
			{
				error(_error_silent, "co-op: %s %ld kept active as the host's (its scripts fly it)",
					coop_trace_tag(object_index), object_index);
				object_set_automatic_deactivation(object_index, FALSE);
			}
			else if (!powered && client_function_values_held(object_index))
			{
				object_set_automatic_deactivation(object_index, TRUE);
			}
			/* (and its functions' inputs the host's, which its controls drive) */
			client_set_function_values(object_index, powered ? look->function_values : NULL);
			if (hatches == UNIT_HATCHES_OPEN && state != _unit_state_opening)
				unit_open(object_index);
			else if (hatches == UNIT_HATCHES_CLOSED && state == _unit_state_opening)
				unit_close(object_index);
			else if (hatches == UNIT_HATCHES_IDLE && state == _unit_state_opening)
				unit_port_animation_idle(object_index);
		}
	}
}

word network_coop_object_names_entry_size(
	void)
{
	return sizeof(struct distributed_coop_object_names);
}

word network_coop_skip_vote_entry_size(
	void)
{
	return sizeof(struct distributed_coop_skip_vote);
}

/* host: a client's pause menu request, done once (its number not the last
done of that machine) */
void network_coop_handle_skip_vote(
	long machine_index,
	void const *entries)
{
	struct distributed_coop_skip_vote const *vote = entries;

	if (!coop_host() || machine_index < 0 || machine_index >= HALO_PORT_MAXIMUM_NETWORK_MACHINES ||
		vote->request <= _coop_pause_request_none || vote->request >= NUMBER_OF_COOP_PAUSE_REQUESTS)
	{
		return;
	}
	if (pause_requests.done_any[machine_index] && pause_requests.done_sequences[machine_index] == vote->sequence)
		return;
	pause_requests.done_any[machine_index] = TRUE;
	pause_requests.done_sequences[machine_index] = vote->sequence;
	host_pause_request(vote->request, machine_index);
}

void network_coop_handle_device_groups(
	void const *entries,
	short count)
{
	struct distributed_coop_device_group const *groups = entries;
	short index;

	if (!coop_client())
		return;
	for (index = 0; index < count; index++)
	{
		struct distributed_coop_device_group const *entry = &groups[index];
		short group_index = device_group_find(entry);
		real value, here;
		word flags;
		boolean runtime, snap;

		if (group_index == NONE || !device_group_network_get(group_index, &here, &flags, &runtime))
			continue;
		if (!distributed_real_valid(entry->value))
			continue;
		value = PIN(entry->value, 0.0f, 1.0f);
		/* Jump straight to the value when the host did, or when a rotation
		entry disagrees with us (we missed the change, or joined late).
		A change entry animates, as it did on the host. */
		snap = (client_devices.seen[group_index] && entry->snaps != client_devices.snaps[group_index]) ||
			(!entry->changed && value != here);
		if (snap || value != here || entry->flags != (byte)flags)
			device_group_network_set(group_index, value, entry->flags, snap);
		client_devices.snaps[group_index] = entry->snaps;
		client_devices.seen[group_index] = TRUE;
	}
}

/* Client: creates or deletes named scenery and devices to match the host.
A difference must show up twice in a row, on the same BSP, so a message
that crosses a BSP switch or a script's create can't cause a false one. */
void network_coop_handle_object_names(
	void const *entries)
{
	struct distributed_coop_object_names const *names = entries;
	short name_index;

	if (mcc_object_names_active()) return;

	if (!coop_client())
		return;
	if (names->structure_bsp_index != global_structure_bsp_index_get() ||
		names->name_count != MIN(global_scenario_get()->object_names.count, MAXIMUM_OBJECT_NAMES_PER_SCENARIO))
	{
		csmemset(client_names_differing, 0, sizeof(client_names_differing));
		return;
	}
	for (name_index = 0; name_index < names->name_count; name_index++)
	{
		byte *differing = &client_names_differing[name_index / 8];
		byte bit = (byte)(1 << (name_index % 8));
		boolean host_has = (names->present[name_index / 8] & bit) != 0;
		long object_index = object_index_from_name_index(name_index);
		short type = object_name_type(name_index);

		if (type < 0 || type >= NUMBER_OF_OBJECT_TYPES || TEST_FLAG(NETWORKED_OBJECT_TYPES, type) ||
			host_has == (object_index != NONE))
		{
			*differing &= (byte)~bit;
			continue;
		}
		if (!(*differing & bit))
		{
			*differing |= bit;
			continue;
		}
		*differing &= (byte)~bit;
		if (host_has)
			object_new_by_name(name_index);
		else if (!object_holds_player(object_index))
			object_delete(object_index);
	}
}

/* client: applies the events held whose host tick has been played (all of
them: the presentation stopped), in order */
static void client_play_pending_events(
	boolean all)
{
	short index = 0;

	while (index < client_pending_events.count &&
		(all || client_pending_events.host_times[index] <= coop_presentation.played_time))
	{
		index++;
	}
	if (!index)
		return;
	{
		short applied;

		for (applied = 0; applied < index; applied++)
			client_apply_event(&client_pending_events.events[applied]);
	}
	client_pending_events.count = (short)(client_pending_events.count - index);
	csmemmove(client_pending_events.events, client_pending_events.events + index,
		client_pending_events.count * sizeof(client_pending_events.events[0]));
	csmemmove(client_pending_events.host_times, client_pending_events.host_times + index,
		client_pending_events.count * sizeof(client_pending_events.host_times[0]));
}

/* client: an event in its turn: held for the presentation of its host tick
while that is still to be played, else (or with no room) at once, after
those held before it */
static void client_event_arrived(
	struct distributed_coop_event const *event,
	long host_time)
{
	if (coop_presentation.playing && host_time > coop_presentation.played_time)
	{
		if (client_pending_events.count == MAXIMUM_PENDING_EVENTS)
			client_play_pending_events(TRUE);
		client_pending_events.events[client_pending_events.count] = *event;
		client_pending_events.host_times[client_pending_events.count] = host_time;
		client_pending_events.count++;
		return;
	}
	client_play_pending_events(TRUE);
	client_apply_event(event);
}

/* client: applies each event once, in order, on the tick its host sent it
is played (client_event_arrived). One on the reliable stream (a host just
reverted: network_coop_host_settling) came once and is applied though a
datagram's later one overtook it. */
void network_coop_handle_events(
	void const *entries,
	short count,
	long host_time,
	boolean reliable)
{
	struct distributed_coop_event const *events = entries;
	short index;

	if (!coop_client())
		return;
	for (index = 0; index < count; index++)
	{
		/* already applied (the comparison handles the number wrapping) */
		boolean later = !coop_events.applied_any || (short)(events[index].number - coop_events.applied_number) > 0;

		/* (an achievement: only on the reliable stream, which brings it once) */
		if (events[index].kind == _coop_event_achievement)
		{
			if (reliable)
				achievements_network_earned(events[index].target, events[index].value);
			continue;
		}

		if (!later && !reliable)
			continue;
		if (later)
			coop_events.applied_number = events[index].number;
		coop_events.applied_any = TRUE;
		/* (not with a number that isn't one) */
		if (!distributed_real_valid(events[index].reals[0]) || !distributed_real_valid(events[index].reals[1]) ||
			!distributed_real_valid(events[index].reals[2]))
		{
			continue;
		}
		client_event_arrived(&events[index], host_time);
	}
}

/* client: keeps the host's presentation of tick host_time, to be played
in its turn (client_play_presentation) */
void network_coop_handle_presentation(
	void const *entries,
	long host_time)
{
	short slot;

	if (!coop_client() || host_time < 0)
		return;
	coop_presentation.heard_time = game_time_get();
	if (coop_presentation.playing && host_time <= coop_presentation.played_time)
		return;
	slot = (short)(host_time % PRESENTATION_BUFFER_COUNT);
	coop_presentation.buffered[slot] = *(struct distributed_coop_presentation const *)entries;
	coop_presentation.buffered_times[slot] = host_time;
	if (!coop_presentation.heard_any || host_time > coop_presentation.newest_time)
		coop_presentation.newest_time = host_time;
	coop_presentation.heard_any = TRUE;
}

/* client: the host's own view of this tick played, kept as the latest (the
one before it the previous), and whether it is drawn instead of this
machine's: while the host's cutscene plays, as split screen co-op draws one
view, player 1's (the host's), while a cutscene plays (main.c's
single_window) and splits as it ends */
static void client_view_record(
	struct distributed_coop_presentation const *presentation,
	boolean host_view)
{
	struct network_coop_view view;
	struct object_datum *filmed;
	boolean valid;

	csmemset(&view, 0, sizeof(view));
	view.object_index = NONE;
	view.position = presentation->camera_position;
	distributed_vector_unpack(&presentation->camera_forward, DISTRIBUTED_UNIT_SCALE, &view.forward);
	distributed_vector_unpack(&presentation->camera_up, DISTRIBUTED_UNIT_SCALE, &view.up);
	view.field_of_view = PIN((real)presentation->camera_field_of_view / FIELD_OF_VIEW_SCALE,
		CAMERA_MINIMUM_FIELD_OF_VIEW, CAMERA_MAXIMUM_FIELD_OF_VIEW);
	filmed = presentation->camera_object_index != NONE &&
		distributed_object_index_valid(presentation->camera_object_index) ?
		object_try_and_get(presentation->camera_object_index) : NULL;
	/* (port: the host's camera is that unit's own eyes: at its copy's eyes
	here, which move with it as it is drawn, looking where the host looks.
	An offset from it two ticks old, in a lifepod tumbling as it crashed,
	put the view elsewhere) */
	if (filmed && (presentation->skip_votes & PRESENTATION_EYES_BIT) &&
		unit_try_and_get(presentation->camera_object_index))
	{
		unit_get_camera_position(presentation->camera_object_index, &view.position);
		view.object_index = presentation->camera_object_index;
	}
	else if (filmed && distributed_real_valid(presentation->camera_object_offset.i) &&
		distributed_real_valid(presentation->camera_object_offset.j) &&
		distributed_real_valid(presentation->camera_object_offset.k) &&
		magnitude_squared3d(&presentation->camera_object_offset) < CAMERA_OBJECT_DISTANCE * CAMERA_OBJECT_DISTANCE * 4.0f)
	{
		point_from_line3d(&filmed->object.position, &presentation->camera_object_offset, 1.0f, &view.position);
		view.object_index = presentation->camera_object_index;
	}
	valid = presentation->camera_field_of_view != 0 && distributed_point_valid(&view.position, CAMERA_WORLD_BOUND) &&
		distributed_axes_make_valid(&view.forward, &view.up) && valid_real_vector3d_axes2(&view.forward, &view.up);
	coop_presentation.view_previous_valid = coop_presentation.view_active && valid;
	coop_presentation.view_previous = coop_presentation.view_latest;
	coop_presentation.view_latest = view;
	coop_presentation.view_active = valid && host_view;
	if (presentation != &coop_presentation.view_source)
		coop_presentation.view_source = *presentation;
	coop_presentation.view_source_host_view = host_view;
	coop_presentation.view_source_valid = TRUE;
}

/* client: a tick with no presentation newer than the last to play. The
view is recorded again from it, so the view drawn holds still (or moves
with the object it is placed by) through the tick, rather than being drawn
again from the last tick's to this one's: the camera stepped back and
forth a tick each time the host's datagram came late. */
static void client_view_hold(
	void)
{
	if (coop_presentation.view_source_valid)
		client_view_record(&coop_presentation.view_source, coop_presentation.view_source_host_view);
}

/* client: whether it draws the host's view: while the host's scripts hold
its camera (camera_control: a cutscene's shots, or camera_set_first_person's
eyes), as split screen co-op shows every player the scripts' camera. Where a
cutscene leaves the camera with the players (Halo's lifepod crash, the
moments before the controls come back) each player has their own view, their
own first person with their own arms, as split screen's do. */
static boolean client_host_view_wanted(
	struct distributed_coop_presentation const *presentation)
{
	return presentation->camera_scripted != 0;
}

static void client_presentation_apply(
	struct distributed_coop_presentation const *presentation)
{
	boolean cinematic = TEST_FLAG(presentation->flags, _presentation_cinematic_bit);
	boolean host_view = client_host_view_wanted(presentation);

	player_input_enable(!presentation->input_disabled);
	/* (and the camera, which the scripts take from the players in the
	lifepod's crash: player_camera_control) */
	scripted_player_control_set_camera_control((presentation->skip_voters & PRESENTATION_CAMERA_LOCKED_BIT) == 0);
	/* the respawn's failure, which a dead player's HUD names (a value no
	host sends is none: hud.c has no message for it) */
	{
		short respawn_failure = (short)((presentation->skip_voters >> PRESENTATION_RESPAWN_FAILURE_SHIFT) &
			PRESENTATION_RESPAWN_FAILURE_MASK);

		players_port_set_respawn_failure(respawn_failure < NUMBER_OF_RESPAWN_FAILURES ? respawn_failure : 0);
	}
	if (presentation->players_vitality_set && distributed_real_valid(presentation->players_maximum_body_vitality) &&
		distributed_real_valid(presentation->players_maximum_shield_vitality) &&
		presentation->players_maximum_body_vitality > 0.0f && presentation->players_maximum_shield_vitality >= 0.0f)
	{
		players_vitality.set = TRUE;
		players_vitality.maximum_body = presentation->players_maximum_body_vitality;
		players_vitality.maximum_shield = presentation->players_maximum_shield_vitality;
	}
	game_allegiance_set_teams(presentation->ally_teams, presentation->friendly_teams);
	if (!presentation->scripted_shake && player_effect_port_scripted_active())
		player_effect_port_scripted_end();

	/* a machine that joined mid-cutscene may already have started it */
	if (cinematic && !coop_presentation.cinematic_started)
	{
		if (!cinematic_in_progress())
			cinematic_start();
		coop_presentation.cinematic_started = TRUE;
	}
	else if (!cinematic)
	{
		client_cinematic_end();
	}
	/* Use the host's view while its scripts hold the camera
	(client_host_view_wanted), a dead player's too: the cutscene's camera wins
	over spectating (shots filmed by a moving Pelican follow this machine's
	copy of it: camera_object_offset; the scripts' first-person camera, the
	eyes of this machine's copy of its unit). A player with no unit and nobody
	to watch also gets the host's view, rather than a dead camera at the
	world origin. */
	client_view_record(presentation, host_view);
	client_host_camera_set((coop_presentation.cinematic_started && presentation->camera_scripted) ||
		coop_presentation.view_active || coop_spectate_nothing_to_watch(0));
	/* (trace: what this client makes of the host's view, as it changes) */
	{
		static long traced[9] = { -1, -1, -1, -1, -1, -1, -1, -1, -1 };
		long now[9];
		char seat[96];

		now[0] = cinematic;
		now[1] = presentation->camera_scripted;
		now[2] = presentation->input_disabled;
		now[3] = (presentation->skip_voters & PRESENTATION_CAMERA_LOCKED_BIT) != 0;
		now[4] = (presentation->skip_votes & PRESENTATION_EYES_BIT) != 0;
		now[5] = host_view;
		now[6] = coop_presentation.view_active;
		now[7] = presentation->camera_object_index;
		now[8] = director_get_perspective(0);
		if (csmemcmp(traced, now, sizeof(now)))
		{
			csmemcpy(traced, now, sizeof(now));
			coop_trace_seat(seat, sizeof(seat));
			error(_error_silent, "co-op view (client): host's cinematic %ld scripted %ld input off %ld camera locked %ld "
				"eyes %ld; wanted %ld drawn %ld; camera object %s; perspective here %ld; player 0 %s",
				now[0], now[1], now[2], now[3], now[4], now[5], now[6], coop_trace_tag(now[7]), now[8], seat);
		}
	}
	/* (also outside a cinematic: a cutscene that leaves the players their
	controls shows the bars too). Only as it changes: each call restarts the
	bars' clock (cinematics.c), so called every tick they never grew in */
	if ((TEST_FLAG(presentation->flags, _presentation_letterbox_bit) != 0) != (cinematic_globals->show_letterbox != 0))
		cinematic_show_letterbox(TEST_FLAG(presentation->flags, _presentation_letterbox_bit));
	objects_port_set_activating_cluster((short)(presentation->activating_cluster - 1));
	if (coop_presentation.host_camera)
	{
		real_vector3d forward, up;

		distributed_vector_unpack(&presentation->camera_forward, DISTRIBUTED_UNIT_SCALE, &forward);
		distributed_vector_unpack(&presentation->camera_up, DISTRIBUTED_UNIT_SCALE, &up);
		real_point3d position = presentation->camera_position;
		struct object_datum *filmed = presentation->camera_object_index != NONE &&
			distributed_object_index_valid(presentation->camera_object_index) ?
			object_try_and_get(presentation->camera_object_index) : NULL;

		/* place the camera relative to this machine's copy of the filmed
		object, which may be a tick behind the host's, and have it drawn
		moving with the object between ticks, as the host's camera point
		relative to it is (render_interpolation.c:
		network_coop_client_camera_object) */
		coop_presentation.camera_object_index = NONE;
		if (filmed && distributed_real_valid(presentation->camera_object_offset.i) &&
			distributed_real_valid(presentation->camera_object_offset.j) &&
			distributed_real_valid(presentation->camera_object_offset.k) &&
			magnitude_squared3d(&presentation->camera_object_offset) < CAMERA_OBJECT_DISTANCE * CAMERA_OBJECT_DISTANCE * 4.0f)
		{
			point_from_line3d(&filmed->object.position, &presentation->camera_object_offset, 1.0f, &position);
			if (coop_presentation.cinematic_started && presentation->camera_scripted)
				coop_presentation.camera_object_index = presentation->camera_object_index;
		}
		/* the host's own first person (not the scripts' camera): through
		the eyes of its player's unit here, which is then not drawn, as the
		host does not draw its own (the view drawn is still the host's,
		network_coop_client_host_view) */
		{
			long eyes_unit = NONE;

			/* (the host says whose eyes the scripts' camera is:
			PRESENTATION_EYES_BIT) */
			if (coop_presentation.view_active && (presentation->skip_votes & PRESENTATION_EYES_BIT))
			{
				eyes_unit = distributed_object_index_valid(presentation->camera_object_index) &&
					unit_try_and_get(presentation->camera_object_index) ? presentation->camera_object_index : NONE;
			}

			if (eyes_unit != NONE)
			{
				if (coop_presentation.first_person_unit_index != eyes_unit)
				{
					scripted_camera_set_first_person(eyes_unit);
					coop_presentation.first_person_unit_index = eyes_unit;
				}
			}
			else
				coop_presentation.first_person_unit_index = NONE;
		}
		/* (where and how widely an observer can look: observer.c's
		match_assert_valid_observer_command) */
		if (coop_presentation.first_person_unit_index == NONE &&
			distributed_point_valid(&position, CAMERA_WORLD_BOUND) && distributed_axes_make_valid(&forward, &up))
		{
			boolean camera_ready = TRUE;

			if (!(coop_presentation.cinematic_started && presentation->camera_scripted) &&
				!coop_presentation.view_active)
			{
				camera_ready = client_watch_host_from_behind(&position, &forward, &up);
			}
			if (camera_ready && valid_real_vector3d_axes2(&forward, &up))
				scripted_camera_set_camera_point_relative(&position, &forward, &up,
					PIN((real)presentation->camera_field_of_view / FIELD_OF_VIEW_SCALE, CAMERA_MINIMUM_FIELD_OF_VIEW,
						CAMERA_MAXIMUM_FIELD_OF_VIEW), 0, NONE);
		}
	}
	else
	{
		coop_presentation.watching_host_valid = FALSE;
		coop_presentation.camera_object_index = NONE;
		coop_presentation.first_person_unit_index = NONE;
	}

	/* start each new fade, backdated to when the host started it */
	if (presentation->fade_start_time != coop_presentation.fade_start_time)
	{
		real_rgb_color color;

		color.red = presentation->fade_color[0] / 255.0f;
		color.green = presentation->fade_color[1] / 255.0f;
		color.blue = presentation->fade_color[2] / 255.0f;
		player_effect_port_screen_fade_set(&color, presentation->fade_ticks,
			TEST_FLAG(presentation->flags, _presentation_fading_out_bit),
			game_time_get() - presentation->fade_elapsed);
		coop_presentation.fade_start_time = presentation->fade_start_time;
	}

	skip_vote.offered = TEST_FLAG(presentation->flags, _presentation_skippable_bit);
	skip_vote.votes = presentation->skip_votes & PRESENTATION_SKIP_VOTES_MASK;
	skip_vote.voters = presentation->skip_voters & PRESENTATION_SKIP_VOTERS_MASK;
	client_apply_hud_state(presentation);
}

/* client, each tick: plays the next of the host's presentations. It moves
one host tick a tick, two when it has fallen behind, and waits when it has
caught up with the newest; a lost tick's place is taken by the one before. */
/* client: through a cutscene, the animations here a tick on (or back) to the
host's ticks played: a tick that played two of the host's, or none, stepped
this machine's animations once, and each such tick left every animation
playing a frame off the host's (a10's crew, two behind by their idles) */
static void client_shift_animations(
	long frames)
{
	struct object_iterator iterator;
	struct object_datum *object;

	object_iterator_new(&iterator, _object_mask_unit | _object_mask_scenery, 0);
	while ((object = object_iterator_next(&iterator)) != NULL)
	{
		long graph_index = object->object.animation.animation_graph_index;
		short animation_index = object->object.animation.state.index;
		struct animation_graph *graph;
		long frame;
		short frame_count;

		if (TEST_FLAG(_object_mask_unit, object->object.type) &&
			((struct unit_datum *)object)->unit.player_index != NONE)
		{
			continue;
		}
		if (graph_index == NONE || animation_index < 0)
			continue;
		graph = animation_graph_definition_get(graph_index);
		if (animation_index >= graph->animations.count)
			continue;
		frame_count = TAG_BLOCK_GET_ELEMENT(&graph->animations, animation_index, struct animation)->frame_count;
		frame = object->object.animation.state.frame_index + frames;
		object->object.animation.state.frame_index = (short)MAX(0, MIN(frame, frame_count - 1));
	}
}

/* The client's clock and the host's run apart (two machines' clocks), so
the presentations wanted fall a tick behind (or ahead) now and then. In a
cutscene the client's clock is brought toward the host's by this much of a
tick a tick while the buffer holds a tick more (or less) than it should
(game_time_port_nudge): a tick's catching up spread over ten, where two of
the host's ticks played in one jerked the camera and what it filmed (Sgt
Johnson's walk in a10, about every seven seconds) */
#define PRESENTATION_CLOCK_NUDGE 0.1f

static void client_play_presentation(
	void)
{
	struct distributed_coop_presentation const *presentation = NULL;
	long lag, best_time = NONE;
	long previous_time = coop_presentation.played_time;
	boolean was_playing = coop_presentation.playing;
	boolean cutscene = network_coop_client_cutscene();
	short index;

	if (!coop_presentation.heard_any)
		return;
	lag = coop_presentation.newest_time - coop_presentation.played_time;
	if (cutscene && lag > PRESENTATION_DELAY_TICKS + 1)
		game_time_port_nudge(PRESENTATION_CLOCK_NUDGE);
	else if (cutscene && lag < PRESENTATION_DELAY_TICKS + 1)
		game_time_port_nudge(-PRESENTATION_CLOCK_NUDGE);
	if (!coop_presentation.playing || lag > PRESENTATION_BUFFER_COUNT || lag < -PRESENTATION_BUFFER_COUNT)
		coop_presentation.played_time = coop_presentation.newest_time - PRESENTATION_DELAY_TICKS;
	/* (two at once only when the nudges have not kept up: in a cutscene, two
	ticks behind; out of one, a tick) */
	else if (lag > PRESENTATION_DELAY_TICKS + (cutscene ? 3 : 1))
		coop_presentation.played_time += 2;
	else if (lag > 0)
		coop_presentation.played_time++;
	else
	{
		client_view_hold();
		if (cutscene && was_playing)
			client_shift_animations(-1);
		return;
	}
	if (cutscene && was_playing && coop_presentation.played_time - previous_time == 2)
		client_shift_animations(1);
	coop_presentation.playing = TRUE;
	for (index = 0; index < PRESENTATION_BUFFER_COUNT; index++)
	{
		long time = coop_presentation.buffered_times[index];

		if (time <= coop_presentation.played_time && time > coop_presentation.played_time - PRESENTATION_BUFFER_COUNT &&
			time > best_time)
		{
			best_time = time;
			presentation = &coop_presentation.buffered[index];
		}
	}
	if (presentation)
		client_presentation_apply(presentation);
	/* (the events of the ticks played, after their presentation) */
	client_play_pending_events(FALSE);
}
