/*
ACHIEVEMENTS.C

The Xbox-style achievements of Halo: Combat Evolved's campaign, earned in
the game and written to its profile's achievements.log (the profile's folder
of the save root's u folder; a built-in profile's, Default or Inverted, is
the u folder's achievements_default_<n>.log), which a companion program
(tools/achievements) shows as they come. Each local player earns them for
the profile they play on; achievements_profile.txt in the u folder names
player 1's profile and the local players' logs, for the program.

Each record of the log is 16 bytes: the achievement's number (a 32-bit
little-endian integer), 0, and when it was earned (a Windows FILETIME, 64
bits). Numbers 1 to 37 are the achievements, in the list's order
(ACHIEVEMENT_*); 100 + level * 4 + difficulty records a level finished on a
difficulty, from which the campaign's three are decided. A number is written
once.

What a level's achievements look for is kept in the game state, so a revert
to a checkpoint undoes what was done since (a mistake, a kill counted). It
is decided where the game runs: alone, or on the host of network co-op,
whose clients' players' achievements it sends them (network_coop.c).

Each profile's achievements are also reported in plain text, a file of
%LOCALAPPDATA%\Halo Waypoint named "<gamertag>-Halo Combat Evolved.txt" (a Windows name
cannot have the title's colon; a character it cannot have is an
underscore): a line for each of the 37, NAME - LOCKED/UNLOCKED - GAMERSCORE -
DESCRIPTION - UNLOCK DATE/TIME (local time, N/A while locked), under the
profile's totals. It is written for every profile as the game opens (the
first profile is taken up), as a profile changes, as an achievement is
unlocked and as the game closes (achievements_report).
*/

/* ---------- headers */

#include "cseries.h"
#include "achievements.h"
#include "cseries/errors.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "game/players.h"
#include "cutscene/cinematics.h"
#include "ai/actors.h"
#include "ai/ai_scenario_definitions.h"
#include "ai/props.h"
#include "devices/devices.h"
#include "hs/hs.h"
#include "scenario/scenario.h"
#include "scenario/scenario_definitions.h"
#include "interface/hud_messaging.h"
#include "items/equipment.h"
#include "items/equipment_definitions.h"
#include "items/weapons.h"
#include "saved games/player_profile.h"
#include "saved games/saved_game_files.h"
#include "interface/player_ui.h"
#include "tag_files/files.h"
#include "main/main.h"
#include "memory/data.h"
#include "network_coop.h"
#include "networking/network_game_globals.h"
#include "networking/network_game_manager.h"
#include "objects/damage.h"
#include "objects/objects.h"
#include "saved games/game_state.h"
#include "tag_files/tag_files.h"
#include "units/units.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* port/linux/src/port_config.c's */
int config_boolean(char const *name);

/* ---------- constants */

/* the achievements' numbers in the log, in the list's order */
enum
{
	ACHIEVEMENT_PILLAR_OF_AUTUMN = 1,
	ACHIEVEMENT_HALO,
	ACHIEVEMENT_TRUTH_AND_RECONCILIATION,
	ACHIEVEMENT_SILENT_CARTOGRAPHER,
	ACHIEVEMENT_ASSAULT_ON_THE_CONTROL_ROOM,
	ACHIEVEMENT_GUILTY_SPARK,
	ACHIEVEMENT_LIBRARY,
	ACHIEVEMENT_TWO_BETRAYALS,
	ACHIEVEMENT_KEYES,
	ACHIEVEMENT_MAW,
	ACHIEVEMENT_BIRTH_OF_A_SPARTAN,
	ACHIEVEMENT_BELIEVE_IN_A_HERO,
	ACHIEVEMENT_LIVING_LEGEND,
	ACHIEVEMENT_STANDARD_OPERATING_BROCEDURE,
	ACHIEVEMENT_BROVERSHIELD,
	ACHIEVEMENT_BRO_HAMMER,
	ACHIEVEMENT_HES_UNSTOPPABLE,
	ACHIEVEMENT_OVERSHIELDS_ARE_FOR_SISSIES,
	ACHIEVEMENT_WALK_IT_OFF,
	ACHIEVEMENT_NO_FLY_ZONE,
	ACHIEVEMENT_HOW_PEDESTRIAN,
	ACHIEVEMENT_ALL_ACCORDING_TO_PLAN,
	ACHIEVEMENT_CLOSE_QUARTERS_COMBAT,
	ACHIEVEMENT_BEACHHEAD,
	ACHIEVEMENT_GRENADIER,
	ACHIEVEMENT_WRAITH_HUNTER,
	ACHIEVEMENT_ILL_BE_TAKING_THAT,
	ACHIEVEMENT_THIS_ONES_FOR_JENKINS,
	ACHIEVEMENT_BREAKING_QUARANTINE,
	ACHIEVEMENT_THAT_JUST_HAPPENED,
	ACHIEVEMENT_SPEED_READER,
	ACHIEVEMENT_LOOK_OUT_FOR_THE_LITTLE_GUYS,
	ACHIEVEMENT_LEAVE_IT_WHERE_IT_LAY,
	ACHIEVEMENT_TYING_UP_LOOSE_ENDS,
	ACHIEVEMENT_POPCORN,
	ACHIEVEMENT_THIS_SIDE_UP,
	ACHIEVEMENT_NEVER_TELL_ME_THE_ODDS,

	/* 100 + level * 4 + difficulty: a level finished on a difficulty */
	ACHIEVEMENT_LEVEL_FINISHED = 100,
	ACHIEVEMENT_NUMBERS = ACHIEVEMENT_LEVEL_FINISHED + 10 * NUMBER_OF_GAME_DIFFICULTY_LEVELS,
};

/* the campaign's levels (main_get_solo_level_from_name) */
enum
{
	_level_pillar_of_autumn,
	_level_halo,
	_level_truth_and_reconciliation,
	_level_silent_cartographer,
	_level_assault_on_the_control_room,
	_level_guilty_spark,
	_level_library,
	_level_two_betrayals,
	_level_keyes,
	_level_maw,
	NUMBER_OF_LEVELS
};

/* the players a level's record keeps (a campaign has at most four) */
#define ACHIEVEMENT_PLAYERS 16
/* the kinds of weapon a player may start a level with */
#define STARTING_WEAPONS 8

/* achievement_player.flags: what a player did in the level */
enum
{
	_achievement_health_damaged_bit,
	_achievement_died_bit,
	_achievement_took_overshield_bit,
	_achievement_took_health_pack_bit,
	_achievement_entered_vehicle_bit,
	_achievement_killed_grunt_bit,
	_achievement_took_other_weapon_bit,
	/* the player has picked up a weapon: what it started with is known */
	_achievement_picked_up_weapon_bit,
	/* the ones earned in the level as they happen, once */
	_achievement_no_fly_zone_bit,
	_achievement_wraith_hunter_bit,
	_achievement_taking_that_bit,
	_achievement_jenkins_bit,
	_achievement_popcorn_bit,
	/* The Maw: thrown from a flipped vehicle during the ride */
	_achievement_ejected_bit,
	/* The Silent Cartographer: fired a shot after the map was activated */
	_achievement_fired_after_map_bit,
};

/* No-Fly Zone, Wraith Hunter, This One's for Jenkins, Popcorn.gif */
#define BANSHEES_DESTROYED 3
#define WRAITHS_DESTROYED 4
#define COMBAT_FORMS_KILLED 50
#define INFECTION_FORMS_KILLED 100
/* Close Quarters Combat: rounds left in the Sniper Rifle */
#define SNIPER_ROUNDS_LEFT 4
/* Speed Reader: the Library within 30 minutes */
#define SPEED_READER_TICKS (30 * 60 * TICKS_PER_SECOND)
/* Breaking Quarantine: 343 Guilty Spark's final lift out of the facility
started within 21 minutes of the level's start */
#define BREAKING_QUARANTINE_TICKS (21 * 60 * TICKS_PER_SECOND)
/* Never Tell Me the Odds: a minute left on the countdown */
#define NEVER_TELL_ME_THE_ODDS_TICKS (60 * TICKS_PER_SECOND)

/* the log in the save root's u folder (platform_translate_path) */
/* a profile's log, in its folder; the logs of the built-in profiles; the one
log of every profile before (moved to the first profile player 1 plays on) */
#define ACHIEVEMENTS_LOG_NAME "achievements.log"
#define ACHIEVEMENTS_DEFAULT_LOG "u:\\achievements_default_%d.log"
#define ACHIEVEMENTS_SHARED_LOG "u:\\achievements.log"
/* player 1's profile name and the local players' logs, for the companion
program (achievements_profiles_changed) */
#define ACHIEVEMENTS_PROFILE "u:\\achievements_profile.txt"

/* a Windows FILETIME's 100 ns from 1601 to 1970 */
#define FILETIME_UNIX_EPOCH 116444736000000000ULL
/* the report of each profile's achievements, a text file of
%LOCALAPPDATA% (platform_achievements_report_write) named
"<gamertag>-<game>.txt" (achievements_report) */
#define ACHIEVEMENTS_REPORT_GAME_FILE "Halo Combat Evolved"
#define ACHIEVEMENTS_REPORT_GAME "Halo: Combat Evolved"
#define ACHIEVEMENTS_REPORT_PROFILES 32
#define ACHIEVEMENTS_REPORT_SIZE 12288

/* ---------- structures */

/* an achievement as the companion program lists it (tools/achievements/
Data.cs, whose list this is: tools/test_achievements_report.py) */
struct achievement_definition
{
	char const *name;
	char const *description;
	short gamerscore;
};

struct achievement_player
{
	unsigned long flags;
	short banshees_destroyed;
	short wraiths_destroyed;
	short combat_forms_killed;
	short infection_forms_killed;
	/* (room for more, as achievement_level's) */
	long reserved[4];
	/* the weapons the player started the level with (Leave It Where It
	Lay): every kind it held before it first picked one up (a level's
	scripts may hand out its loadout after the player appears) */
	long starting_weapons[STARTING_WEAPONS];
};

/* game state: saved and reverted with the checkpoints */
struct achievement_level
{
	/* the campaign level, NONE for any other map */
	short level;
	short difficulty;
	/* when it began (Speed Reader) */
	long start_time;
	/* Keyes: an Elite left the level alive (Tying Up Loose Ends) */
	boolean elite_left_alive;
	/* The Maw's escape: the countdown began (the ride, d40's timer_begin;
	it ends with the level, whose endgame_cinematics pause it: the trench
	scene's pause along the way is not its end) */
	boolean ride_started;
	boolean ride_ended;
	byte pad;
	short ride_ticks_left;
	short pad2;
	/* Truth and Reconciliation's first encounter (covenant_area2's arrival
	wave): placed, a player detected by one of it, and its end */
	boolean first_encounter_placed;
	boolean first_encounter_detected;
	boolean first_encounter_over;
	/* The Silent Cartographer: a beach marine lost, the beach stormed (the
	Warthog's Pelican made), and the map activated */
	boolean beach_marine_lost;
	boolean beach_stormed;
	boolean map_activated;
	/* 343 Guilty Spark: the facility escaped (the swamp at the top of the
	final lift reached), and a pad */
	boolean quarantine_escaped;
	boolean pad3;
	/* (room for more, so that adding them leaves the game state's size, and
	the saved games, as they are) */
	/* (the arrival wave's Covenant placed, and killed: the survivors the
	scripts move on to the next area, mission_area3, are not killed) */
	short first_encounter_arrivals;
	short first_encounter_arrivals_killed;
	/* 343 Guilty Spark: when "The Flood" title card came (Breaking
	Quarantine's clock: game time, which a pause stops), NONE before */
	long quarantine_start_time;
	long reserved[28];
	struct achievement_player players[ACHIEVEMENT_PLAYERS];
};

/* ---------- globals */

static struct achievement_level *achievement_level;

/* what a level's moments are found by, from its scenario (not saved: the
same after a revert) */
static struct
{
	/* Truth and Reconciliation: the first encounter and its arrival wave's
	squads */
	long first_encounter;
	short arrival_squads[9];
	/* The Silent Cartographer: the beach marines' encounter, and the Pelican
	that brings the Warthog once the beach is taken */
	long beach_marine_encounter;
	short warthog_pelican_name;
	/* Keyes: the Elites its ending cinematic places (not the level's) */
	long keyes_outro_encounter;
	/* Keyes: the Elites its intro cinematic places to fight the Flood for
	the camera and erases after it (enc3_1_intro and enc3_2_intro: all of
	enc3_1_cov, and enc3_2_cov's intro squad) */
	long keyes_intro_encounter;
	long keyes_intro_squad_encounter;
	short keyes_intro_squad;
} achievement_names;

/* each local player's profile's log, and which numbers it has (read when
the player's profile changes, then kept up to date) */
static struct
{
	char path[MAXIMUM_FILENAME_LENGTH + 32];
	byte logged[(ACHIEVEMENT_NUMBERS + 7) / 8];
} achievements_logs[MAXIMUM_NUMBER_OF_LOCAL_PLAYERS];

/* the achievements, by their numbers less one (ACHIEVEMENT_*) */
static struct achievement_definition const achievement_definitions[] =
{
	{ "Pillar of Autumn", "Finish the first mission of the Campaign on any difficulty.", 25 },
	{ "Halo", "Finish the second mission of the Campaign on any difficulty.", 25 },
	{ "Truth and Reconciliation", "Finish the third mission of the Campaign on any difficulty.", 25 },
	{ "The Silent Cartographer", "Finish the fourth mission of the Campaign on any difficulty.", 25 },
	{ "Assault on the Control Room", "Finish the fifth mission of the Campaign on any difficulty.", 25 },
	{ "343 Guilty Spark", "Finish the sixth mission of the Campaign on any difficulty.", 25 },
	{ "The Library", "Finish the seventh mission of the Campaign on any difficulty.", 25 },
	{ "Two Betrayals", "Finish the eighth mission of the Campaign on any difficulty.", 25 },
	{ "Keyes", "Finish the ninth mission of the Campaign on any difficulty.", 25 },
	{ "The Maw", "Finish the final mission of the Campaign on any difficulty.", 25 },
	{ "Birth of a Spartan", "Finish the Campaign on Normal.", 10 },
	{ "Believe in a Hero", "Finish the Campaign on Heroic (unlocks achievement for Normal, if not earned).", 20 },
	{ "Living Legend", "Finish the Campaign on Legendary (unlocks achievement for Normal and Heroic, if not earned).", 50 },
	{ "Standard Operating Brocedure", "Complete any level on Normal difficulty cooperatively.", 10 },
	{ "Brovershield", "Complete any level on Heroic difficulty cooperatively.", 20 },
	{ "Bro Hammer", "Complete any level on Legendary difficulty cooperatively.", 50 },
	{ "He's Unstoppable!", "Complete any level on Heroic difficulty or higher without taking health damage.", 20 },
	{ "Overshields are for Sissies", "Complete the level \"Pillar of Autumn\" on Legendary without picking up an Overshield.", 10 },
	{ "Walk it Off", "Complete the level \"Pillar of Autumn\" on Legendary without picking up a health kit.", 25 },
	{ "No-Fly Zone", "Destroy three Banshees in the level Halo on any difficulty.", 10 },
	{ "How Pedestrian", "Complete the level \"Halo\" on any difficulty without entering a vehicle.", 25 },
	{ "All According to Plan...", "Kill all the enemies in the first encounter of the level \"Truth and Reconciliation\" without being detected.", 10 },
	{ "Close Quarters Combat", "Complete the level \"Truth and Reconciliation\" with at least four rounds left in your Sniper Rifle.", 25 },
	{ "Beachhead", "Storm the Beach on the level \"The Silent Cartographer\" without losing any marines on Heroic difficulty or above.", 10 },
	{ "Grenadier", "After activating the map in the level \"The Silent Cartographer\" complete the rest of your mission without firing a shot on Heroic difficulty or above.", 25 },
	{ "Wraith Hunter", "Destroy four Wraith tanks in \"Assault on the Control Room\" with the Scorpion tank, in a single play.", 10 },
	{ "I'll Be Taking That!", "Pilot a Banshee on the level \"Assault on the Control Room\".", 25 },
	{ "This One's for Jenkins!", "Kill 50 Flood Combat Forms on the level \"343 Guilty Spark\" on Heroic difficulty or higher.", 10 },
	{ "Breaking Quarantine", "Escape the Forerunner facility on the level \"343 Guilty Spark\" in 21 minutes.", 25 },
	{ "That Just Happened", "Complete the level \"The Library\" on Heroic difficulty or higher without dying.", 10 },
	{ "Speed Reader", "Complete the level \"The Library\" on Legendary difficulty in 30 minutes or less.", 25 },
	{ "Look Out for the Little Guys", "Complete the level \"Two Betrayals\" on Heroic difficulty or higher without killing any Grunts.", 10 },
	{ "Leave It Where It Lay", "Complete the level \"Two Betrayals\" on Legendary difficulty without picking up a new weapon.", 25 },
	{ "Tying Up Loose Ends", "Kill every Elite on the level \"Keyes\" on Heroic difficulty or above.", 10 },
	{ "Popcorn.gif", "Kill 100 Flood Infection Forms on the level \"Keyes\" on Heroic difficulty or above.", 25 },
	{ "This Side Up", "Complete the Warthog ride on the level \"The Maw\" without being forcibly ejected from your vehicle.", 10 },
	{ "Never Tell Me the Odds", "Complete the Warthog ride on the level \"The Maw\" on Legendary difficulty with at least a minute remaining on the countdown.", 25 },
};

/* the reports written last, each profile's, written again as the game
closes (achievements_report_at_exit) */
static struct
{
	long count;
	/* (being made: not written as the game closes meanwhile) */
	volatile boolean making;
	boolean exit_registered;
	struct
	{
		char file[128];
		char gamertag[64];
		long unlocked, gamerscore;
		char body[ACHIEVEMENTS_REPORT_SIZE];
	} profiles[ACHIEVEMENTS_REPORT_PROFILES];
} achievements_reports;

/* port/linux/src/sdl_platform.c's: a file of %LOCALAPPDATA% (the
developer's Linux build: $XDG_DATA_HOME, else ~/.local/share), by its UTF-8
name, written whole; 0 if it could not be */
int platform_achievements_report_write(char const *name, char const *text, unsigned long length);

/* ---------- private code */

static boolean achievements_on(
	void)
{
	return config_boolean("game.achievements") != 0;
}

/* this machine decides a campaign level's achievements: alone, or the host
of network co-op (a client's come from its host), not the editor */
static struct achievement_level *achievements_deciding(
	void)
{
	if (!achievement_level || achievement_level->level == NONE || game_in_editor() ||
		game_connection() == _game_connection_network_client)
	{
		return NULL;
	}
	return achievement_level;
}

static struct achievement_player *achievements_player(
	long player_index)
{
	struct achievement_level *level = achievements_deciding();
	long slot;

	if (!level || player_index == NONE || !player_try_and_get(player_index))
		return NULL;
	slot = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);
	return slot >= 0 && slot < ACHIEVEMENT_PLAYERS ? &level->players[slot] : NULL;
}

/* whether a tag's name starts with prefix (its folder), any case */
static boolean tag_in_folder(
	long definition_index,
	char const *prefix)
{
	char const *name;
	unsigned long length = strlen(prefix);

	if (definition_index == NONE)
		return FALSE;
	name = tag_get_name(definition_index);
	return name && strlen(name) >= length && _strnicmp(name, prefix, length) == 0;
}

static boolean object_in_folder(
	long object_index,
	char const *prefix)
{
	struct object_datum *object = object_index != NONE ? object_try_and_get(object_index) : NULL;

	return object && tag_in_folder(object->definition_index, prefix);
}

/* an Elite's body, not the Flood's of one (its folder is its own) */
static boolean object_is_elite(
	long object_index)
{
	struct object_datum *object = object_try_and_get(object_index);

	return object && object->object.type == _object_type_biped &&
		tag_in_folder(object->definition_index, "characters\\elite\\");
}

/* the log of the profile the local player plays on: in the profile's folder,
or the u folder's for a built-in one; FALSE without a profile */
static boolean achievements_log_path(
	short local_player_index,
	char *path,
	size_t size)
{
	struct player_profile profile;
	char directory[MAXIMUM_FILENAME_LENGTH + 1];
	long profile_index;
	size_t length;

	if (local_player_index < 0 || local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS)
		return FALSE;
	profile_index = player_ui_get_active_player_profile_index(local_player_index);
	if (profile_index == NONE)
		return FALSE;
	csmemset(&profile, 0, sizeof(profile));
	player_ui_get_active_player_profile(local_player_index, &profile);
	if (TEST_FLAG(profile.flags, _player_profile_default_profile_bit))
	{
		snprintf(path, size, ACHIEVEMENTS_DEFAULT_LOG, (int)(profile.flags >> 8));
		return TRUE;
	}
	if (!saved_game_file_get_path_to_enclosing_directory(profile_index, directory) || !directory[0])
		return FALSE;
	length = strlen(directory);
	snprintf(path, size, "%s%s" ACHIEVEMENTS_LOG_NAME, directory,
		directory[length - 1] == '\\' || directory[length - 1] == '/' ? "" : "\\");
	return TRUE;
}

/* the achievements earned before they were kept per profile (the one log
of every profile) go to the first profile player 1 plays on, and that log
is emptied */
static void achievements_move_shared_log(
	char const *path)
{
	FILE *shared;
	FILE *file;
	unsigned char record[16];
	long moved = 0;

	file = fopen(path, "rb");
	if (file)
	{
		fclose(file);
		return;
	}
	shared = fopen(ACHIEVEMENTS_SHARED_LOG, "rb");
	if (!shared)
		return;
	file = fopen(path, "ab");
	if (!file)
	{
		fclose(shared);
		return;
	}
	while (fread(record, sizeof(record), 1, shared) == 1)
	{
		fwrite(record, sizeof(record), 1, file);
		moved++;
	}
	fclose(file);
	fclose(shared);
	shared = fopen(ACHIEVEMENTS_SHARED_LOG, "wb");
	if (shared)
		fclose(shared);
	error(_error_silent, "achievements: %ld records of the shared log moved to %s", moved, path);
}

/* the local player's profile's log, read when it is not the one read
before; NULL without a profile */
static byte *achievements_logged_for(
	short local_player_index)
{
	char path[MAXIMUM_FILENAME_LENGTH + 32];
	FILE *file;
	unsigned char record[16];

	if (!achievements_log_path(local_player_index, path, sizeof(path)))
		return NULL;
	if (!strcmp(achievements_logs[local_player_index].path, path))
		return achievements_logs[local_player_index].logged;
	csstrncpy(achievements_logs[local_player_index].path, path, sizeof(achievements_logs[local_player_index].path) - 1);
	achievements_logs[local_player_index].path[sizeof(achievements_logs[local_player_index].path) - 1] = 0;
	csmemset(achievements_logs[local_player_index].logged, 0, sizeof(achievements_logs[local_player_index].logged));
	if (local_player_index == 0)
		achievements_move_shared_log(path);
	file = fopen(path, "rb");
	if (file)
	{
		while (fread(record, sizeof(record), 1, file) == 1)
		{
			unsigned long number = record[0] | (record[1] << 8) | (record[2] << 16) | ((unsigned long)record[3] << 24);

			if (number < ACHIEVEMENT_NUMBERS)
				achievements_logs[local_player_index].logged[number / 8] |= (byte)(1 << (number % 8));
		}
		fclose(file);
	}
	return achievements_logs[local_player_index].logged;
}

static boolean achievements_logged_has(
	byte const *logged,
	long number)
{
	return logged && number >= 0 && number < ACHIEVEMENT_NUMBERS &&
		(logged[number / 8] & (1 << (number % 8))) != 0;
}

static void achievements_record_slot(short slot, long number);

/* the campaign's three: every level finished on the difficulty or a harder
one (Legendary earns Heroic's and Normal's) */
static void achievements_check_campaign(
	short local_player_index)
{
	byte const *logged = achievements_logged_for(local_player_index);
	static short const earned[] =
	{
		ACHIEVEMENT_BIRTH_OF_A_SPARTAN,
		ACHIEVEMENT_BELIEVE_IN_A_HERO,
		ACHIEVEMENT_LIVING_LEGEND,
	};
	short index;

	for (index = 0; index < NUMBEROF(earned); index++)
	{
		short difficulty = (short)(_game_difficulty_level_normal + index);
		short level;
		boolean all = TRUE;

		for (level = 0; level < NUMBER_OF_LEVELS && all; level++)
		{
			short harder;
			boolean finished = FALSE;

			for (harder = difficulty; harder < NUMBER_OF_GAME_DIFFICULTY_LEVELS && !finished; harder++)
				finished = achievements_logged_has(logged, ACHIEVEMENT_LEVEL_FINISHED + level * NUMBER_OF_GAME_DIFFICULTY_LEVELS + harder);
			all = finished;
		}
		if (all)
			achievements_record_slot(local_player_index, earned[index]);
	}
}

/* a profile's name in UTF-8 */
static long achievements_name_utf8(
	wchar_t const *name,
	char *text,
	long size)
{
	long length = 0;
	long index;

	for (index = 0; index < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH && name[index] && length < size - 5; index++)
	{
		unsigned long code = (unsigned long)name[index] & 0xFFFFUL;

		/* (a pair of UTF-16 surrogates, one character) */
		if (code >= 0xD800 && code < 0xDC00 && index + 1 < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH &&
			((unsigned long)name[index + 1] & 0xFFFFUL) >= 0xDC00 && ((unsigned long)name[index + 1] & 0xFFFFUL) < 0xE000)
		{
			code = 0x10000UL + ((code - 0xD800) << 10) + (((unsigned long)name[index + 1] & 0xFFFFUL) - 0xDC00);
			index++;
		}
		if (code < 0x80)
			text[length++] = (char)code;
		else if (code < 0x800)
		{
			text[length++] = (char)(0xC0 | (code >> 6));
			text[length++] = (char)(0x80 | (code & 0x3F));
		}
		else if (code < 0x10000)
		{
			text[length++] = (char)(0xE0 | (code >> 12));
			text[length++] = (char)(0x80 | ((code >> 6) & 0x3F));
			text[length++] = (char)(0x80 | (code & 0x3F));
		}
		else
		{
			text[length++] = (char)(0xF0 | (code >> 18));
			text[length++] = (char)(0x80 | ((code >> 12) & 0x3F));
			text[length++] = (char)(0x80 | ((code >> 6) & 0x3F));
			text[length++] = (char)(0x80 | (code & 0x3F));
		}
	}
	text[length] = 0;
	return length;
}

/* a time as the report gives it: local, to the second */
static void achievements_report_time(
	time_t when,
	char *text,
	size_t size)
{
	struct tm *local = localtime(&when);

	if (!local || !strftime(text, size, "%Y-%m-%d %H:%M:%S", local))
		snprintf(text, size, "unknown");
}

/* appended to a report's text, as far as it fits */
static void achievements_report_append(
	char *text,
	long *length,
	char const *format,
	...)
{
	va_list arguments;
	int written;

	if (*length >= ACHIEVEMENTS_REPORT_SIZE - 1)
		return;
	va_start(arguments, format);
	written = vsnprintf(text + *length, (size_t)(ACHIEVEMENTS_REPORT_SIZE - *length), format, arguments);
	va_end(arguments);
	if (written > 0)
		*length = MIN(*length + written, ACHIEVEMENTS_REPORT_SIZE - 1);
}

/* a report's file, of the profile's name and the game's: characters that
cannot be in a Windows file's name are underscores */
static void achievements_report_file(
	char const *gamertag,
	char *file,
	size_t size)
{
	char name[64];
	size_t index;

	csstrncpy(name, gamertag, sizeof(name) - 1);
	name[sizeof(name) - 1] = 0;
	for (index = 0; name[index]; index++)
	{
		unsigned char character = (unsigned char)name[index];

		if (character < 0x20 || strchr("\\/:*?\"<>|", character))
			name[index] = '_';
	}
	/* (nor end in a space or a full stop) */
	for (index = strlen(name); index > 0 && (name[index - 1] == ' ' || name[index - 1] == '.'); index--)
		name[index - 1] = '_';
	snprintf(file, size, "%s-" ACHIEVEMENTS_REPORT_GAME_FILE ".txt", name[0] ? name : "_");
}

/* a report written: its header (the profile, its totals, when and why it
was written) and its list (achievements_report) */
static void achievements_report_write_profile(
	long report_index,
	char const *reason)
{
	char header[512];
	char now[32];
	char *text;
	long header_length, body_length;
	long total = 0;
	short number;

	for (number = 0; number < (short)NUMBEROF(achievement_definitions); number++)
		total += achievement_definitions[number].gamerscore;
	achievements_report_time(time(NULL), now, sizeof(now));
	header_length = snprintf(header, sizeof(header),
		"Gamertag: %s\r\nGame: " ACHIEVEMENTS_REPORT_GAME "\r\nAchievements unlocked: %ld of %d\r\n"
		"Gamerscore: %ld of %ld\r\nLast updated: %s (%s)\r\n\r\n",
		achievements_reports.profiles[report_index].gamertag, achievements_reports.profiles[report_index].unlocked,
		(int)NUMBEROF(achievement_definitions), achievements_reports.profiles[report_index].gamerscore,
		total, now, reason);
	if (header_length <= 0 || header_length >= (long)sizeof(header))
		return;
	body_length = (long)strlen(achievements_reports.profiles[report_index].body);
	text = malloc((size_t)(header_length + body_length));
	if (!text)
		return;
	memcpy(text, header, (size_t)header_length);
	memcpy(text + header_length, achievements_reports.profiles[report_index].body, (size_t)body_length);
	if (!platform_achievements_report_write(achievements_reports.profiles[report_index].file, text,
		(unsigned long)(header_length + body_length)))
	{
		error(_error_silent, "achievements: could not write the report %s", achievements_reports.profiles[report_index].file);
	}
	free(text);
}

/* the reports written again as the game closes (exit, from whichever
thread closes it: what they say is the last made, unless being made) */
static void achievements_report_at_exit(
	void)
{
	long report_index;

	if (achievements_reports.making)
		return;
	for (report_index = 0; report_index < achievements_reports.count; report_index++)
		achievements_report_write_profile(report_index, "game closed");
}

/* each profile's report written: the game opened, a profile changed, an
achievement unlocked. Its list holds every achievement in the list's order:
its name, LOCKED or UNLOCKED, its gamerscore, its description and when it
was unlocked (the profile's achievements.log), " - " between them */
static void achievements_report(
	char const *reason)
{
	long indices[ACHIEVEMENTS_REPORT_PROFILES];
	word count = ACHIEVEMENTS_REPORT_PROFILES;
	short index;
	long report_count = 0;

	if (!achievements_on())
		return;
	achievements_reports.making = TRUE;
	player_profiles_enumerate_available_to_local_player_index(NONE, &count, indices, FALSE);
	for (index = 0; index < (short)count && report_count < ACHIEVEMENTS_REPORT_PROFILES; index++)
	{
		struct player_profile profile;
		char directory[MAXIMUM_FILENAME_LENGTH + 1];
		char path[MAXIMUM_FILENAME_LENGTH + 32];
		unsigned long long unlocked[NUMBEROF(achievement_definitions) + 1];
		unsigned char record[16];
		char *body = achievements_reports.profiles[report_count].body;
		long body_length = 0;
		long number;
		size_t length;
		FILE *file;

		/* (an index whose profile reads: saved_game_files.c's valid bit) */
		if (!((unsigned long)indices[index] & 0x80000000UL))
			continue;
		csmemset(&profile, 0, sizeof(profile));
		if (!player_profile_get(indices[index], &profile) ||
			!achievements_name_utf8(profile.player_name, achievements_reports.profiles[report_count].gamertag,
				sizeof(achievements_reports.profiles[report_count].gamertag)) ||
			!player_profile_get_enclosing_directory_path(indices[index], directory) || !directory[0])
		{
			continue;
		}
		length = strlen(directory);
		snprintf(path, sizeof(path), "%s%s" ACHIEVEMENTS_LOG_NAME, directory,
			directory[length - 1] == '\\' || directory[length - 1] == '/' ? "" : "\\");
		/* (when each was unlocked: its first record's FILETIME) */
		csmemset(unlocked, 0, sizeof(unlocked));
		file = fopen(path, "rb");
		if (file)
		{
			while (fread(record, sizeof(record), 1, file) == 1)
			{
				unsigned long long when = 0;
				short byte_index;

				number = record[0] | (record[1] << 8) | (record[2] << 16) | ((long)record[3] << 24);
				for (byte_index = 7; byte_index >= 0; byte_index--)
					when = (when << 8) | record[8 + byte_index];
				if (number >= 1 && number <= (long)NUMBEROF(achievement_definitions) && !unlocked[number])
					unlocked[number] = when ? when : FILETIME_UNIX_EPOCH;
			}
			fclose(file);
		}
		achievements_report_file(achievements_reports.profiles[report_count].gamertag,
			achievements_reports.profiles[report_count].file, sizeof(achievements_reports.profiles[report_count].file));
		achievements_reports.profiles[report_count].unlocked = 0;
		achievements_reports.profiles[report_count].gamerscore = 0;
		body[0] = 0;
		achievements_report_append(body, &body_length,
			"NAME - LOCKED/UNLOCKED - GAMERSCORE - DESCRIPTION - UNLOCK DATE/TIME\r\n");
		for (number = 1; number <= (long)NUMBEROF(achievement_definitions); number++)
		{
			struct achievement_definition const *definition = &achievement_definitions[number - 1];
			char when[32];

			if (unlocked[number])
			{
				achievements_report_time((time_t)((unlocked[number] - FILETIME_UNIX_EPOCH) / 10000000ULL), when, sizeof(when));
				achievements_reports.profiles[report_count].unlocked++;
				achievements_reports.profiles[report_count].gamerscore += definition->gamerscore;
			}
			achievements_report_append(body, &body_length, "%s - %s - %d - %s - %s\r\n", definition->name,
				unlocked[number] ? "UNLOCKED" : "LOCKED", (int)definition->gamerscore, definition->description,
				unlocked[number] ? when : "N/A");
		}
		report_count++;
	}
	achievements_reports.count = report_count;
	achievements_reports.making = FALSE;
	for (index = 0; index < (short)report_count; index++)
		achievements_report_write_profile(index, reason);
	if (!achievements_reports.exit_registered)
	{
		achievements_reports.exit_registered = TRUE;
		atexit(achievements_report_at_exit);
	}
}

/* for the companion program, written to the u folder when it changes: the
name of player 1's profile (its header), then each local player's log (u
folder's, player 1's first: the list is player 1's, the pop-ups anyone's) */
void achievements_profiles_changed(
	void)
{
	static char written[1024];
	static boolean reported;
	char text[1024];
	char path[MAXIMUM_FILENAME_LENGTH + 32];
	struct player_profile profile;
	long length;
	short local_player_index;
	FILE *file;

	/* (each profile's report: the first as the game opens, its last
	profile taken up) */
	achievements_report(reported ? "profile changed" : "game opened");
	reported = TRUE;
	if (!achievements_on() || player_ui_get_active_player_profile_index(0) == NONE)
		return;
	csmemset(&profile, 0, sizeof(profile));
	player_ui_get_active_player_profile(0, &profile);
	length = achievements_name_utf8(profile.player_name, text, 64);
	if (!length)
		return;
	for (local_player_index = 0; local_player_index < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; local_player_index++)
	{
		char const *relative;

		if (!achievements_log_path(local_player_index, path, sizeof(path)))
			continue;
		/* (as from the u folder) */
		relative = path;
		if ((relative[0] == 'u' || relative[0] == 'U') && relative[1] == ':')
			relative += relative[2] == '\\' || relative[2] == '/' ? 3 : 2;
		if (length + (long)strlen(relative) + 2 >= (long)sizeof(text))
			break;
		text[length++] = '\n';
		strcpy(text + length, relative);
		length += (long)strlen(relative);
	}
	text[length++] = '\n';
	text[length] = 0;
	if (!strcmp(written, text))
		return;
	file = fopen(ACHIEVEMENTS_PROFILE, "wb");
	if (!file)
	{
		error(_error_silent, "achievements: could not write %s", ACHIEVEMENTS_PROFILE);
		return;
	}
	fwrite(text, (size_t)length, 1, file);
	fclose(file);
	csstrncpy(written, text, sizeof(written) - 1);
	written[sizeof(written) - 1] = 0;
}

/* the profile slot (player_ui's local player, whose profile it is) of a
game's local player: in a game on this machine alone, the game's local
player is the controller it plays with (main.c's create_local_players), so
a campaign played alone with the second controller is local player 1 of
profile slot 0, as the game saves its levels (player_profile_save_level_completed
by slot); a network game's are the slots */
static short achievements_profile_slot(
	short local_player_index)
{
	short slot;

	if (game_connection() != _game_connection_local || local_player_index < 0 ||
		local_player_index >= MAXIMUM_NUMBER_OF_LOCAL_PLAYERS)
	{
		return local_player_index;
	}
	for (slot = 0; slot < player_spawn_count && slot < MAXIMUM_NUMBER_OF_LOCAL_PLAYERS; slot++)
	{
		short controller = player_ui_get_single_player_local_player_controller(slot);

		if ((controller == NONE ? slot : controller) == local_player_index)
			return slot;
	}
	/* (alone: whichever controller, the first slot's) */
	return player_spawn_count <= 1 ? 0 : local_player_index;
}

static void achievements_record_slot(short slot, long number);

/* a game's local player earned it: its profile slot's log */
static void achievements_record(
	short local_player_index,
	long number)
{
	achievements_record_slot(achievements_profile_slot(local_player_index), number);
}

/* the profile slot's log gets the number, once */
static void achievements_record_slot(
	short local_player_index,
	long number)
{
	FILE *file;
	unsigned char record[16];
	unsigned long long when;
	byte *logged;
	short index;

	if (!achievements_on() || number <= 0 || number >= ACHIEVEMENT_NUMBERS)
		return;
	logged = achievements_logged_for(local_player_index);
	if (!logged)
	{
		error(_error_silent, "achievements: local player %d has no profile, %ld not written", (int)local_player_index, number);
		return;
	}
	if (achievements_logged_has(logged, number))
		return;
	when = FILETIME_UNIX_EPOCH + (unsigned long long)time(NULL) * 10000000ULL;
	csmemset(record, 0, sizeof(record));
	for (index = 0; index < 4; index++)
		record[index] = (unsigned char)(number >> (8 * index));
	for (index = 0; index < 8; index++)
		record[8 + index] = (unsigned char)(when >> (8 * index));
	file = fopen(achievements_logs[local_player_index].path, "ab");
	if (!file)
	{
		error(_error_silent, "achievements: could not write %s", achievements_logs[local_player_index].path);
		return;
	}
	fwrite(record, sizeof(record), 1, file);
	fclose(file);
	logged[number / 8] |= (byte)(1 << (number % 8));
	error(_error_silent, "achievements: %ld earned by local player %d (%s)", number, (int)local_player_index,
		achievements_logs[local_player_index].path);
	if (number >= ACHIEVEMENT_LEVEL_FINISHED)
		achievements_check_campaign(local_player_index);
	else
		achievements_report("achievement unlocked");
}

/* a player earned it: this machine's (logged here) or, on a co-op host, a
client's (sent to it) */
static void achievement_earned(
	long player_index,
	short achievement)
{
	struct player_datum *player = player_try_and_get(player_index);

	if (!player)
		return;
	if (player->local_player_index != NONE)
		achievements_record(player->local_player_index, achievement);
	else if (game_connection() == _game_connection_network_server)
		network_coop_host_send_achievement(player_index, achievement);
}

static void achievement_earned_by_all(
	short achievement)
{
	struct data_iterator iterator;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
		achievement_earned(iterator.datum_index, achievement);
}

static short achievements_player_count(
	void)
{
	struct data_iterator iterator;
	short count = 0;

	data_iterator_new(&iterator, player_data);
	while (data_iterator_next(&iterator))
		count++;
	return count;
}

/* the level being played: the co-op host's game's, else the solo one */
static short achievements_current_level(
	void)
{
	if (network_coop_active())
	{
		struct network_game *game = network_game_get_game();

		return game ? main_get_solo_level_from_name(game->map.name) : NONE;
	}
	if (game_connection() != _game_connection_local || game_engine_running())
		return NONE;
	return main_get_current_solo_level();
}

/* Leave It Where It Lay: a weapon the player started with */
static boolean achievement_starting_weapon(
	struct achievement_player *record,
	long definition_index)
{
	short index;

	for (index = 0; index < STARTING_WEAPONS; index++)
	{
		if (record->starting_weapons[index] == definition_index)
			return TRUE;
	}
	return FALSE;
}

static void achievement_starting_weapon_add(
	struct achievement_player *record,
	long definition_index)
{
	short index;

	if (definition_index == NONE || achievement_starting_weapon(record, definition_index))
		return;
	for (index = 0; index < STARTING_WEAPONS; index++)
	{
		if (record->starting_weapons[index] == NONE)
		{
			record->starting_weapons[index] = definition_index;
			return;
		}
	}
}

/* Close Quarters Combat: the rounds (loaded and not) of the Sniper Rifle
the player's unit carries, 0 without one */
static short achievement_sniper_rounds(
	long unit_index)
{
	struct unit_datum *unit = unit_index != NONE ? (struct unit_datum *)object_try_and_get(unit_index) : NULL;
	short best = 0;
	short index;

	if (!unit || !TEST_FLAG(_object_mask_unit, unit->object.type))
		return 0;
	for (index = 0; index < MAXIMUM_WEAPONS_PER_UNIT; index++)
	{
		long weapon_index = unit->unit.weapon_object_indices[index];
		struct weapon_datum *weapon;

		if (!object_in_folder(weapon_index, "weapons\\sniper"))
			continue;
		weapon = weapon_get(weapon_index);
		best = (short)MAX(best, weapon->weapon.magazines[0].rounds_loaded + weapon->weapon.magazines[0].rounds_total);
	}
	return best;
}

static boolean achievements_unit_in_encounter(long unit_index, long encounter_index);

/* Keyes: an Elite of its cinematics', the intro's or the ending's, not the
level's (Tying Up Loose Ends) */
static boolean achievements_keyes_cinematic_elite(
	long unit_index)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get(unit_index);
	struct actor_datum *actor;

	if (achievements_unit_in_encounter(unit_index, achievement_names.keyes_outro_encounter) ||
		achievements_unit_in_encounter(unit_index, achievement_names.keyes_intro_encounter))
	{
		return TRUE;
	}
	if (!unit || !TEST_FLAG(_object_mask_unit, unit->object.type) || unit->unit.actor_index == NONE ||
		achievement_names.keyes_intro_squad == NONE)
	{
		return FALSE;
	}
	actor = actor_try_and_get(unit->unit.actor_index);
	return actor && achievements_unit_in_encounter(unit_index, achievement_names.keyes_intro_squad_encounter) &&
		actor->meta.squad_index == achievement_names.keyes_intro_squad;
}

/* for debug.txt: a unit's encounter and squad (as the scenario names them),
its character and where it is */
static void achievements_unit_describe(
	long unit_index,
	char *text,
	size_t size)
{
	struct scenario *scenario = global_scenario_get();
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get(unit_index);
	struct actor_datum *actor = NULL;
	char const *encounter_name = "no encounter";
	char const *squad_name = "no squad";

	if (!unit)
	{
		snprintf(text, size, "%ld, gone", unit_index);
		return;
	}
	if (TEST_FLAG(_object_mask_unit, unit->object.type) && unit->unit.actor_index != NONE)
		actor = actor_try_and_get(unit->unit.actor_index);
	if (actor && scenario && actor->meta.encounter_index != NONE)
	{
		long encounter_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(actor->meta.encounter_index);

		if (encounter_index >= 0 && encounter_index < scenario->ai_encounters.count)
		{
			struct encounter_definition *encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, encounter_index,
				struct encounter_definition);

			encounter_name = encounter->name;
			if (actor->meta.squad_index >= 0 && actor->meta.squad_index < encounter->squads.count)
				squad_name = TAG_BLOCK_GET_ELEMENT(&encounter->squads, actor->meta.squad_index, struct squad_definition)->name;
		}
	}
	snprintf(text, size, "%ld, %s, %s/%s, at %.1f %.1f %.1f", unit_index, tag_get_name(unit->definition_index),
		encounter_name, squad_name, unit->object.position.x, unit->object.position.y, unit->object.position.z);
}

/* Tying Up Loose Ends: no Elite left alive in the level (the ending
cinematic's are not the level's) */
static boolean achievements_elites_all_dead(
	void)
{
	struct object_iterator iterator;
	struct object_datum *object;

	object_iterator_new(&iterator, _object_mask_biped, 0);
	while ((object = object_iterator_next(&iterator)) != NULL)
	{
		if (tag_in_folder(object->definition_index, "characters\\elite\\") &&
			!TEST_FLAG(object->object.damage_flags, _object_dead_bit) &&
			!achievements_keyes_cinematic_elite(iterator.index))
		{
			char text[256];

			achievements_unit_describe(iterator.index, text, sizeof(text));
			error(_error_silent, "achievements: an Elite alive as Keyes ends (%s)", text);
			return FALSE;
		}
	}
	return TRUE;
}

/* the scenario's encounter of the name, NONE without one */
static long achievements_encounter_named(
	char const *name)
{
	struct scenario *scenario = global_scenario_get();
	short index;

	for (index = 0; scenario && index < scenario->ai_encounters.count; index++)
	{
		struct encounter_definition *encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, index,
			struct encounter_definition);

		if (!_stricmp(encounter->name, name))
			return index;
	}
	return NONE;
}

static short achievements_squad_named(
	long encounter_index,
	char const *name)
{
	struct scenario *scenario = global_scenario_get();
	struct encounter_definition *encounter;
	short index;

	if (!scenario || encounter_index == NONE)
		return NONE;
	encounter = TAG_BLOCK_GET_ELEMENT(&scenario->ai_encounters, encounter_index, struct encounter_definition);
	for (index = 0; index < encounter->squads.count; index++)
	{
		if (!_stricmp(TAG_BLOCK_GET_ELEMENT(&encounter->squads, index, struct squad_definition)->name, name))
			return index;
	}
	return NONE;
}

static void achievements_find_names(
	short level)
{
	struct scenario *scenario = global_scenario_get();
	short index;

	achievement_names.first_encounter = NONE;
	for (index = 0; index < NUMBEROF(achievement_names.arrival_squads); index++)
		achievement_names.arrival_squads[index] = NONE;
	achievement_names.beach_marine_encounter = NONE;
	achievement_names.warthog_pelican_name = NONE;
	achievement_names.keyes_outro_encounter = NONE;
	achievement_names.keyes_intro_encounter = NONE;
	achievement_names.keyes_intro_squad_encounter = NONE;
	achievement_names.keyes_intro_squad = NONE;
	if (!scenario)
		return;
	switch (level)
	{
	case _level_truth_and_reconciliation:
		/* (a50's mission_area2: enc_area2_ini places the arrival wave,
		these squads, all at once; enc_area2_wave_2 and enc_back_area2's
		waves after it are not the first encounter) */
		{
			static char const *const arrival_squad_names[] =
			{
				"turret_gunner_a", "turret_gunner_b", "grunts_left", "grunts_middle", "grunts_right",
				"elites_right", "elites_left", "jackals_left", "jackals_right",
			};

			achievement_names.first_encounter = achievements_encounter_named("covenant_area2");
			for (index = 0; index < NUMBEROF(achievement_names.arrival_squads); index++)
			{
				achievement_names.arrival_squads[index] =
					achievements_squad_named(achievement_names.first_encounter, arrival_squad_names[index]);
			}
		}
		break;
	case _level_silent_cartographer:
		/* (b30's mission_beach_lz makes hog_pelican once beach_lz/arch_toon,
		the beach's last, is dead) */
		achievement_names.beach_marine_encounter = achievements_encounter_named("beach_lz_marine");
		achievement_names.warthog_pelican_name = scenario_object_name_index_from_string(scenario, "hog_pelican");
		break;
	case _level_keyes:
		/* (d20's cinematic_outro places outro_cov's Elites just before the
		level is won) */
		achievement_names.keyes_outro_encounter = achievements_encounter_named("outro_cov");
		/* (and the intro's: mission's enc3_1_intro_cleanup and
		enc3_2_intro_cleanup erase them alive when it ends) */
		achievement_names.keyes_intro_encounter = achievements_encounter_named("enc3_1_cov");
		achievement_names.keyes_intro_squad_encounter = achievements_encounter_named("enc3_2_cov");
		achievement_names.keyes_intro_squad =
			achievements_squad_named(achievement_names.keyes_intro_squad_encounter, "intro");
		break;
	}
}

/* a unit's actor, in its encounter and squad */
static boolean achievements_unit_in_encounter(
	long unit_index,
	long encounter_index)
{
	struct unit_datum *unit = (struct unit_datum *)object_try_and_get(unit_index);
	struct actor_datum *actor;

	if (!unit || encounter_index == NONE || !TEST_FLAG(_object_mask_unit, unit->object.type) ||
		unit->unit.actor_index == NONE)
	{
		return FALSE;
	}
	actor = actor_try_and_get(unit->unit.actor_index);
	return actor && DATUM_INDEX_TO_ABSOLUTE_INDEX(actor->meta.encounter_index) == encounter_index;
}

/* whether the actor is of Truth and Reconciliation's first encounter, its
arrival wave */
static boolean achievements_actor_arrival(
	struct actor_datum *actor)
{
	short index;

	if (!actor || achievement_names.first_encounter == NONE || actor->meta.encounter_index == NONE ||
		DATUM_INDEX_TO_ABSOLUTE_INDEX(actor->meta.encounter_index) != achievement_names.first_encounter)
	{
		return FALSE;
	}
	for (index = 0; index < NUMBEROF(achievement_names.arrival_squads); index++)
	{
		if (achievement_names.arrival_squads[index] != NONE &&
			actor->meta.squad_index == achievement_names.arrival_squads[index])
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* whether the actor knows a player is there: it has acknowledged an enemy
prop of a player's unit (a body it found, a sound it heard, a friend's
death, are not one) */
static boolean achievements_actor_detected_player(
	struct actor_datum *actor)
{
	long prop_index = actor->meta.first_prop_index;
	short guard = 0;

	while (prop_index != NONE && guard++ < 256)
	{
		struct prop_datum *prop = prop_try_and_get(prop_index);
		struct unit_datum *unit;

		if (!prop)
			break;
		unit = prop->unit_index != NONE ? (struct unit_datum *)object_try_and_get(prop->unit_index) : NULL;
		if (prop->enemy && prop->state == _prop_state_acknowledged && unit &&
			TEST_FLAG(_object_mask_unit, unit->object.type) && unit->unit.player_index != NONE)
		{
			return TRUE;
		}
		prop_index = prop->next_prop_index;
	}
	return FALSE;
}

/* Truth and Reconciliation's first encounter, the Covenant there on arrival
(enc_area2_ini's): All According to Plan when every one of them has been
killed, by anyone, none of them having detected a player */
static void achievements_update_first_encounter(
	struct achievement_level *level)
{
	struct data_iterator iterator;
	struct actor_datum *actor;
	short living = 0;

	if (level->level != _level_truth_and_reconciliation || level->first_encounter_over ||
		achievement_names.first_encounter == NONE)
	{
		return;
	}
	data_iterator_new(&iterator, actor_data);
	while ((actor = (struct actor_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct object_datum *unit;

		if (!achievements_actor_arrival(actor))
			continue;
		unit = actor->meta.unit_index != NONE ? object_try_and_get(actor->meta.unit_index) : NULL;
		if (!unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit))
			continue;
		living++;
		if (!level->first_encounter_detected && achievements_actor_detected_player(actor))
		{
			level->first_encounter_detected = TRUE;
			error(_error_silent, "achievements: Truth and Reconciliation's first encounter detected a player");
		}
	}
	/* (placed all at once: the most seen living at once is how many) */
	if (living > 0 && !level->first_encounter_placed)
	{
		level->first_encounter_placed = TRUE;
		error(_error_silent, "achievements: Truth and Reconciliation's first encounter placed, %d", (int)living);
	}
	if (living + level->first_encounter_arrivals_killed > level->first_encounter_arrivals)
		level->first_encounter_arrivals = (short)(living + level->first_encounter_arrivals_killed);
	if (level->first_encounter_placed && level->first_encounter_arrivals_killed >= level->first_encounter_arrivals)
	{
		level->first_encounter_over = TRUE;
		error(_error_silent, "achievements: Truth and Reconciliation's first encounter over (%d killed), %s",
			(int)level->first_encounter_arrivals_killed, level->first_encounter_detected ? "detected" : "undetected");
		if (!level->first_encounter_detected)
			achievement_earned_by_all(ACHIEVEMENT_ALL_ACCORDING_TO_PLAN);
	}
}

/* The Silent Cartographer: the beach stormed (Beachhead: no marine lost
before, on Heroic or harder) and the map activated (Grenadier's start) */
static void achievements_update_cartographer(
	struct achievement_level *level)
{
	if (level->level != _level_silent_cartographer)
		return;
	if (!level->beach_stormed && achievement_names.warthog_pelican_name != NONE &&
		object_index_from_name_index(achievement_names.warthog_pelican_name) != NONE)
	{
		level->beach_stormed = TRUE;
		error(_error_silent, "achievements: the Silent Cartographer's beach stormed, %s",
			level->beach_marine_lost ? "a marine lost" : "no marine lost");
		if (!level->beach_marine_lost && level->difficulty >= _game_difficulty_level_hard)
			achievement_earned_by_all(ACHIEVEMENT_BEACHHEAD);
	}
	if (!level->map_activated && hs_runtime_port_scenario_boolean("global_shafta_switched") == TRUE)
	{
		level->map_activated = TRUE;
		error(_error_silent, "achievements: the Silent Cartographer's map activated");
	}
}

/* 343 Guilty Spark: Breaking Quarantine when the swamp at the top of the
final lift out of the facility is reached (its loading zone: structure BSP
5, which c10's mission_c10 waits for before mission_swamp_b), within 21
minutes of "The Flood" title card (achievements_title_shown): game time,
which pausing stops */
#define GUILTY_SPARK_FINAL_SWAMP_BSP 5

static void achievements_update_guilty_spark(
	struct achievement_level *level)
{
	long elapsed;

	if (level->level != _level_guilty_spark || level->quarantine_escaped || level->quarantine_start_time == NONE ||
		global_structure_bsp_index_get() != GUILTY_SPARK_FINAL_SWAMP_BSP)
	{
		return;
	}
	level->quarantine_escaped = TRUE;
	elapsed = game_time_get() - level->quarantine_start_time;
	error(_error_silent, "achievements: 343 Guilty Spark's facility escaped %ld ticks after the Flood's title card (%ld allowed)",
		elapsed, (long)BREAKING_QUARANTINE_TICKS);
	if (elapsed <= BREAKING_QUARANTINE_TICKS)
		achievement_earned_by_all(ACHIEVEMENT_BREAKING_QUARANTINE);
}

/* Keyes: an Elite erased alive by the level's scripts (ai_erase: its
actor goes first, its unit after, achievements_object_deleted, which loses
Tying Up Loose Ends): named for debug.txt while its encounter and squad are
still its own */
void achievements_actor_erased(
	long actor_index)
{
	struct achievement_level *level = achievements_deciding();
	struct actor_datum *actor = actor_try_and_get(actor_index);
	struct object_datum *unit;
	char text[256];

	if (!level || level->level != _level_keyes || level->difficulty < _game_difficulty_level_hard || !actor ||
		actor->meta.unit_index == NONE)
	{
		return;
	}
	unit = object_try_and_get(actor->meta.unit_index);
	if (!unit || !tag_in_folder(unit->definition_index, "characters\\elite\\") ||
		TEST_FLAG(unit->object.damage_flags, _object_dead_bit) || achievements_keyes_cinematic_elite(actor->meta.unit_index))
	{
		return;
	}
	achievements_unit_describe(actor->meta.unit_index, text, sizeof(text));
	error(_error_silent, "achievements: Keyes's scripts erase an Elite alive (%s)", text);
}

/* a chapter title card shown (cinematics.c): 343 Guilty Spark's "The Flood"
(chapter_flood, after the x50 cinematic) starts Breaking Quarantine's clock */
void achievements_title_shown(
	char const *name)
{
	struct achievement_level *level = achievements_deciding();

	if (!level || level->level != _level_guilty_spark || level->quarantine_start_time != NONE || !name ||
		strcmp(name, "chapter_flood"))
	{
		return;
	}
	level->quarantine_start_time = game_time_get();
	error(_error_silent, "achievements: 343 Guilty Spark's Flood title card, Breaking Quarantine's clock started");
}

/* The Maw: the countdown's start (achievements_update, each tick) */
static void achievements_update_ride(
	struct achievement_level *level)
{
	struct hud_timer_state timer;
	short ticks;

	if (level->level != _level_maw || level->ride_started)
		return;
	hud_messaging_port_timer_get(&timer);
	ticks = scripted_hud_get_timer_ticks();
	if (timer.enabled && !timer.paused && ticks > 0 && !cinematic_in_progress())
	{
		level->ride_started = TRUE;
		error(_error_silent, "achievements: the Maw's ride begins, %d ticks on the countdown", ticks);
	}
}

/* the ticks left on the countdown, hidden or not (paused at the end) */
static long achievements_countdown_left(
	void)
{
	struct hud_timer_state timer;

	hud_messaging_port_timer_get(&timer);
	if (timer.ticks == NONE)
		return 0;
	return timer.paused ? timer.ticks : timer.ticks + timer.reference_time - game_time_get();
}

/* ---------- public code */

void achievements_initialize(
	void)
{
	achievement_level = (struct achievement_level *)game_state_malloc("achievements", NULL,
		sizeof(struct achievement_level));
}

void achievements_initialize_for_new_map(
	void)
{
	if (!achievement_level)
		return;
	csmemset(achievement_level, 0, sizeof(*achievement_level));
	csmemset(achievement_level->players, NONE, sizeof(achievement_level->players));
	{
		short index;

		for (index = 0; index < ACHIEVEMENT_PLAYERS; index++)
		{
			struct achievement_player *record = &achievement_level->players[index];

			record->flags = 0;
			record->banshees_destroyed = 0;
			record->wraiths_destroyed = 0;
			record->combat_forms_killed = 0;
			record->infection_forms_killed = 0;
		}
	}
	achievement_level->level = achievements_current_level();
	achievement_level->difficulty = game_difficulty_level_get();
	achievement_level->start_time = game_time_get();
	achievement_level->quarantine_start_time = NONE;
	achievements_find_names(achievement_level->level);
}

void achievements_update(
	void)
{
	struct achievement_level *level = achievements_deciding();
	struct data_iterator iterator;
	struct player_datum *player;

	if (!level)
		return;
	achievements_update_ride(level);
	achievements_update_first_encounter(level);
	achievements_update_cartographer(level);
	achievements_update_guilty_spark(level);
	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct achievement_player *record = achievements_player(iterator.datum_index);
		struct unit_datum *unit;
		short index;

		if (!record || TEST_FLAG(record->flags, _achievement_picked_up_weapon_bit) || player->unit_index == NONE)
			continue;
		unit = unit_get(player->unit_index);
		for (index = 0; index < MAXIMUM_WEAPONS_PER_UNIT; index++)
		{
			struct object_datum *weapon = unit->unit.weapon_object_indices[index] != NONE ?
				object_try_and_get(unit->unit.weapon_object_indices[index]) : NULL;

			if (weapon)
				achievement_starting_weapon_add(record, weapon->definition_index);
		}
	}
}

void achievements_won_map(
	void)
{
	struct achievement_level *level = achievements_deciding();
	struct data_iterator iterator;
	struct player_datum *player;
	short difficulty;
	boolean heroic, legendary;

	if (!level || level->level < 0 || level->level >= NUMBER_OF_LEVELS)
		return;
	difficulty = (short)PIN(level->difficulty, 0, NUMBER_OF_GAME_DIFFICULTY_LEVELS - 1);
	heroic = difficulty >= _game_difficulty_level_hard;
	legendary = difficulty >= _game_difficulty_level_impossible;
	error(_error_silent, "achievements: level %d won on difficulty %d", level->level, difficulty);

	/* the level, and the level on the difficulty (the campaign's three) */
	achievement_earned_by_all((short)(ACHIEVEMENT_PILLAR_OF_AUTUMN + level->level));
	achievement_earned_by_all((short)(ACHIEVEMENT_LEVEL_FINISHED + level->level * NUMBER_OF_GAME_DIFFICULTY_LEVELS + difficulty));
	/* cooperatively: two players or more, on Normal or harder */
	if (achievements_player_count() >= 2 && difficulty >= _game_difficulty_level_normal)
	{
		achievement_earned_by_all(ACHIEVEMENT_STANDARD_OPERATING_BROCEDURE);
		if (heroic)
			achievement_earned_by_all(ACHIEVEMENT_BROVERSHIELD);
		if (legendary)
			achievement_earned_by_all(ACHIEVEMENT_BRO_HAMMER);
	}

	data_iterator_new(&iterator, player_data);
	while ((player = (struct player_datum *)data_iterator_next(&iterator)) != NULL)
	{
		struct achievement_player *record = achievements_player(iterator.datum_index);
		long player_index = iterator.datum_index;

		if (!record)
			continue;
		if (heroic && !TEST_FLAG(record->flags, _achievement_health_damaged_bit))
			achievement_earned(player_index, ACHIEVEMENT_HES_UNSTOPPABLE);
		switch (level->level)
		{
		case _level_pillar_of_autumn:
			if (legendary && !TEST_FLAG(record->flags, _achievement_took_overshield_bit))
				achievement_earned(player_index, ACHIEVEMENT_OVERSHIELDS_ARE_FOR_SISSIES);
			if (legendary && !TEST_FLAG(record->flags, _achievement_took_health_pack_bit))
				achievement_earned(player_index, ACHIEVEMENT_WALK_IT_OFF);
			break;
		case _level_halo:
			if (!TEST_FLAG(record->flags, _achievement_entered_vehicle_bit))
				achievement_earned(player_index, ACHIEVEMENT_HOW_PEDESTRIAN);
			break;
		case _level_truth_and_reconciliation:
			if (achievement_sniper_rounds(player->unit_index) >= SNIPER_ROUNDS_LEFT)
				achievement_earned(player_index, ACHIEVEMENT_CLOSE_QUARTERS_COMBAT);
			break;
		case _level_silent_cartographer:
			if (heroic && level->map_activated && !TEST_FLAG(record->flags, _achievement_fired_after_map_bit))
				achievement_earned(player_index, ACHIEVEMENT_GRENADIER);
			break;
		case _level_maw:
			/* (the ride finished: begun, and the level won, the countdown
			paused at its end) */
			if (level->ride_started)
			{
				long left = achievements_countdown_left();

				if (!level->ride_ended)
				{
					level->ride_ended = TRUE;
					level->ride_ticks_left = (short)PIN(left, 0, SHORT_MAX);
					error(_error_silent, "achievements: the Maw's ride ends, %ld ticks left", left);
				}
				if (!TEST_FLAG(record->flags, _achievement_ejected_bit))
					achievement_earned(player_index, ACHIEVEMENT_THIS_SIDE_UP);
				if (legendary && left >= NEVER_TELL_ME_THE_ODDS_TICKS)
					achievement_earned(player_index, ACHIEVEMENT_NEVER_TELL_ME_THE_ODDS);
			}
			break;
		case _level_library:
			if (heroic && !TEST_FLAG(record->flags, _achievement_died_bit))
				achievement_earned(player_index, ACHIEVEMENT_THAT_JUST_HAPPENED);
			if (legendary && game_time_get() - level->start_time <= SPEED_READER_TICKS)
				achievement_earned(player_index, ACHIEVEMENT_SPEED_READER);
			break;
		case _level_two_betrayals:
			if (heroic && !TEST_FLAG(record->flags, _achievement_killed_grunt_bit))
				achievement_earned(player_index, ACHIEVEMENT_LOOK_OUT_FOR_THE_LITTLE_GUYS);
			if (legendary && !TEST_FLAG(record->flags, _achievement_took_other_weapon_bit))
				achievement_earned(player_index, ACHIEVEMENT_LEAVE_IT_WHERE_IT_LAY);
			break;
		case _level_keyes:
			if (heroic && !level->elite_left_alive && achievements_elites_all_dead())
				achievement_earned(player_index, ACHIEVEMENT_TYING_UP_LOOSE_ENDS);
			break;
		}
	}
}

void achievements_body_damaged(
	long object_index)
{
	struct unit_datum *unit;
	struct achievement_player *record;

	if (!achievements_deciding())
		return;
	unit = (struct unit_datum *)object_try_and_get(object_index);
	if (!unit || unit->object.type != _object_type_biped)
		return;
	record = achievements_player(unit->unit.player_index);
	if (record)
		SET_FLAG(record->flags, _achievement_health_damaged_bit, TRUE);
}

/* Wraith Hunter: whether the player's unit is in the Scorpion now */
static boolean achievements_player_in_scorpion(
	long player_index)
{
	struct player_datum *player = player_try_and_get(player_index);
	struct object_datum *unit = player && player->unit_index != NONE ? object_try_and_get(player->unit_index) : NULL;

	return unit && object_in_folder(unit->object.parent_object_index, "vehicles\\scorpion\\");
}

/* Wraith Hunter: a Wraith destroyed counts for the player whose Scorpion's
guns dealt the blow that destroyed it (its shell's or bullet's damage, or
fired by them in it), and for each player who hurt it and is in the
Scorpion when it is destroyed (a marine riding on the Scorpion, or its
burning, may deal the last of it) */
static void achievements_wraith_destroyed(
	long object_index,
	struct damage_data const *damage)
{
	struct unit_datum *wraith = (struct unit_datum *)object_try_and_get(object_index);
	long owner_player_index = damage ? damage->owner_player_index : NONE;
	long owner_object_index = damage ? damage->owner_object_index : NONE;
	struct object_datum *owner = owner_object_index != NONE ? object_try_and_get(owner_object_index) : NULL;
	long credited[MAXIMUM_ATTACKERS_PER_UNIT + 1];
	short credited_count = 0;
	short index;

	if (!wraith || !TEST_FLAG(_object_mask_unit, wraith->object.type))
		return;
	if (owner_player_index != NONE && damage &&
		(tag_in_folder(damage->definition_index, "vehicles\\scorpion\\") ||
			(owner && tag_in_folder(owner->definition_index, "vehicles\\scorpion\\")) ||
			(owner && object_in_folder(owner->object.parent_object_index, "vehicles\\scorpion\\"))))
	{
		credited[credited_count++] = owner_player_index;
	}
	for (index = 0; index < MAXIMUM_ATTACKERS_PER_UNIT; index++)
	{
		long attacker = wraith->unit.attackers[index].player_index;
		short seen;
		boolean again = FALSE;

		if (attacker == NONE || wraith->unit.attackers[index].game_time_stamp == (unsigned long)NONE ||
			!achievements_player_in_scorpion(attacker))
		{
			continue;
		}
		for (seen = 0; seen < credited_count; seen++)
			again = again || credited[seen] == attacker;
		if (!again)
			credited[credited_count++] = attacker;
	}
	error(_error_silent, "achievements: a Wraith (%ld) destroyed by %s (player %08lx, %s), %d credited",
		object_index, damage ? tag_get_name(damage->definition_index) : "nothing", owner_player_index,
		owner ? tag_get_name(owner->definition_index) : "no object", (int)credited_count);
	for (index = 0; index < credited_count; index++)
	{
		struct achievement_player *record = achievements_player(credited[index]);

		if (!record)
			continue;
		record->wraiths_destroyed++;
		error(_error_silent, "achievements: player %08lx has destroyed %d Wraiths with the Scorpion",
			credited[index], (int)record->wraiths_destroyed);
		if (record->wraiths_destroyed >= WRAITHS_DESTROYED && !TEST_FLAG(record->flags, _achievement_wraith_hunter_bit))
		{
			SET_FLAG(record->flags, _achievement_wraith_hunter_bit, TRUE);
			achievement_earned(credited[index], ACHIEVEMENT_WRAITH_HUNTER);
		}
	}
}

void achievements_object_killed(
	long object_index,
	struct damage_data const *damage)
{
	struct achievement_level *level = achievements_deciding();
	struct achievement_player *record;
	long owner_player_index = damage ? damage->owner_player_index : NONE;
	long owner_object_index = damage ? damage->owner_object_index : NONE;
	struct object_datum *owner = owner_object_index != NONE ? object_try_and_get(owner_object_index) : NULL;
	boolean heroic;

	if (level && level->level == _level_assault_on_the_control_room && object_in_folder(object_index, "vehicles\\wraith\\"))
	{
		achievements_wraith_destroyed(object_index, damage);
		return;
	}
	if (!level || !(record = achievements_player(owner_player_index)))
		return;
	heroic = level->difficulty >= _game_difficulty_level_hard;
	switch (level->level)
	{
	case _level_halo:
		/* No-Fly Zone: a Banshee itself destroyed */
		if (object_in_folder(object_index, "vehicles\\banshee\\") &&
			++record->banshees_destroyed >= BANSHEES_DESTROYED &&
			!TEST_FLAG(record->flags, _achievement_no_fly_zone_bit))
		{
			SET_FLAG(record->flags, _achievement_no_fly_zone_bit, TRUE);
			achievement_earned(owner_player_index, ACHIEVEMENT_NO_FLY_ZONE);
		}
		break;
	case _level_guilty_spark:
		if (heroic && object_in_folder(object_index, "characters\\floodcombat") &&
			++record->combat_forms_killed >= COMBAT_FORMS_KILLED &&
			!TEST_FLAG(record->flags, _achievement_jenkins_bit))
		{
			SET_FLAG(record->flags, _achievement_jenkins_bit, TRUE);
			achievement_earned(owner_player_index, ACHIEVEMENT_THIS_ONES_FOR_JENKINS);
		}
		break;
	case _level_two_betrayals:
		if (object_in_folder(object_index, "characters\\grunt\\"))
			SET_FLAG(record->flags, _achievement_killed_grunt_bit, TRUE);
		break;
	case _level_keyes:
		if (heroic && (object_in_folder(object_index, "characters\\flood_infection\\") ||
				object_in_folder(object_index, "characters\\floodinfection\\")) &&
			++record->infection_forms_killed >= INFECTION_FORMS_KILLED &&
			!TEST_FLAG(record->flags, _achievement_popcorn_bit))
		{
			SET_FLAG(record->flags, _achievement_popcorn_bit, TRUE);
			achievement_earned(owner_player_index, ACHIEVEMENT_POPCORN);
		}
		break;
	}
}

void achievements_player_died(
	long player_index)
{
	struct achievement_player *record = achievements_player(player_index);

	if (record)
	{
		SET_FLAG(record->flags, _achievement_died_bit, TRUE);
		SET_FLAG(record->flags, _achievement_health_damaged_bit, TRUE);
	}
}

void achievements_player_picked_up_weapon(
	long player_index,
	long definition_index)
{
	struct achievement_player *record = achievements_player(player_index);

	/* (the weapons the player started with may be picked up again, for
	their ammunition) */
	if (!record)
		return;
	SET_FLAG(record->flags, _achievement_picked_up_weapon_bit, TRUE);
	if (!achievement_starting_weapon(record, definition_index))
		SET_FLAG(record->flags, _achievement_took_other_weapon_bit, TRUE);
}

void achievements_player_picked_up_powerup(
	long player_index,
	long definition_index)
{
	struct achievement_player *record = achievements_player(player_index);
	struct equipment_definition *definition;

	if (!record || definition_index == NONE)
		return;
	definition = equipment_definition_get(definition_index);
	if (definition->equipment.powerup_type == _equipment_powerup_overshield)
		SET_FLAG(record->flags, _achievement_took_overshield_bit, TRUE);
	else if (definition->equipment.powerup_type == _equipment_powerup_health)
		SET_FLAG(record->flags, _achievement_took_health_pack_bit, TRUE);
}

void achievements_player_entered_seat(
	long player_index,
	long vehicle_index)
{
	struct achievement_level *level = achievements_deciding();
	struct achievement_player *record = achievements_player(player_index);
	struct player_datum *player = player_try_and_get(player_index);
	struct unit_datum *vehicle;

	if (!level || !record || !player)
		return;
	vehicle = (struct unit_datum *)object_try_and_get(vehicle_index);
	if (!vehicle || vehicle->object.type != _object_type_vehicle)
		return;
	SET_FLAG(record->flags, _achievement_entered_vehicle_bit, TRUE);
	/* I'll Be Taking That!: a Banshee's pilot */
	if (level->level == _level_assault_on_the_control_room &&
		tag_in_folder(vehicle->definition_index, "vehicles\\banshee\\") &&
		player->unit_index != NONE && vehicle->unit.driver_object_index == player->unit_index &&
		!TEST_FLAG(record->flags, _achievement_taking_that_bit))
	{
		SET_FLAG(record->flags, _achievement_taking_that_bit, TRUE);
		achievement_earned(player_index, ACHIEVEMENT_ILL_BE_TAKING_THAT);
	}
}

void achievements_player_ejected(
	long unit_index)
{
	struct achievement_level *level = achievements_deciding();
	struct unit_datum *unit;
	struct achievement_player *record;

	/* (the Maw's ride only: begun, to the level's end) */
	if (!level || level->level != _level_maw || !level->ride_started || level->ride_ended)
		return;
	unit = (struct unit_datum *)object_try_and_get(unit_index);
	if (!unit || !TEST_FLAG(_object_mask_unit, unit->object.type))
		return;
	record = achievements_player(unit->unit.player_index);
	if (record && !TEST_FLAG(record->flags, _achievement_ejected_bit))
	{
		SET_FLAG(record->flags, _achievement_ejected_bit, TRUE);
		error(_error_silent, "achievements: player %08lx thrown from a flipped vehicle on the Maw", unit->unit.player_index);
	}
}

void achievements_unit_died(
	long unit_index)
{
	struct achievement_level *level = achievements_deciding();
	struct unit_datum *unit;

	/* All According to Plan: one of the first encounter's arrival wave
	killed, by anyone, while still of it (not once moved on to the next
	area's: mission_area3) */
	if (level && level->level == _level_truth_and_reconciliation && level->first_encounter_placed &&
		!level->first_encounter_over)
	{
		unit = (struct unit_datum *)object_try_and_get(unit_index);
		if (unit && TEST_FLAG(_object_mask_unit, unit->object.type) && unit->unit.actor_index != NONE &&
			achievements_actor_arrival(actor_try_and_get(unit->unit.actor_index)))
		{
			level->first_encounter_arrivals_killed++;
		}
	}
	/* Beachhead: a beach marine lost before the beach was stormed */
	if (level && level->level == _level_silent_cartographer && !level->beach_stormed && !level->beach_marine_lost &&
		achievements_unit_in_encounter(unit_index, achievement_names.beach_marine_encounter))
	{
		level->beach_marine_lost = TRUE;
		error(_error_silent, "achievements: a beach marine (%ld) died before the beach was stormed", unit_index);
	}
}

void achievements_weapon_fired(
	long owner_object_index)
{
	struct achievement_level *level = achievements_deciding();
	struct unit_datum *unit;
	struct achievement_player *record;

	/* Grenadier: a shot after the map was activated, by a player's hand or
	from the seat whose weapon it is (grenades and melee are not shots) */
	if (!level || level->level != _level_silent_cartographer || !level->map_activated)
		return;
	unit = owner_object_index != NONE ? (struct unit_datum *)object_try_and_get(owner_object_index) : NULL;
	if (!unit || !TEST_FLAG(_object_mask_unit, unit->object.type))
		return;
	if (unit->unit.player_index == NONE)
	{
		long controller = unit->unit.gunner_object_index != NONE ? unit->unit.gunner_object_index : unit->unit.driver_object_index;

		unit = controller != NONE ? (struct unit_datum *)object_try_and_get(controller) : NULL;
		if (!unit || !TEST_FLAG(_object_mask_unit, unit->object.type))
			return;
	}
	record = achievements_player(unit->unit.player_index);
	if (record && !TEST_FLAG(record->flags, _achievement_fired_after_map_bit))
	{
		SET_FLAG(record->flags, _achievement_fired_after_map_bit, TRUE);
		error(_error_silent, "achievements: player %08lx fired after the map was activated", unit->unit.player_index);
	}
}

void achievements_object_deleted(
	long object_index)
{
	struct achievement_level *level = achievements_deciding();
	struct object_datum *object;

	/* Keyes: an Elite taken out of the level alive voids Tying Up Loose Ends */
	if (!level || level->level != _level_keyes || level->elite_left_alive || !object_is_elite(object_index) ||
		achievements_keyes_cinematic_elite(object_index))
	{
		return;
	}
	object = object_get(object_index);
	if (!TEST_FLAG(object->object.damage_flags, _object_dead_bit))
	{
		char text[256];

		level->elite_left_alive = TRUE;
		achievements_unit_describe(object_index, text, sizeof(text));
		error(_error_silent, "achievements: an Elite left Keyes alive (%s): Tying Up Loose Ends lost", text);
	}
}

void achievements_network_earned(
	long player_index,
	short achievement)
{
	struct player_datum *player;

	if (achievement <= 0 || achievement >= ACHIEVEMENT_NUMBERS)
		return;
	player = player_try_and_get(player_index);
	if (player && player->local_player_index != NONE)
		achievements_record(player->local_player_index, achievement);
}
