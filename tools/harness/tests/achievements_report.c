/*
ACHIEVEMENTS_REPORT.C (test)

Each profile's report of its achievements (achievements.c's
achievements_report): written for every profile that reads, named
"<gamertag>-Halo Combat Evolved.txt" with a name Windows can keep, its
header's totals, and a line for every achievement in the list's order
(NAME - LOCKED/UNLOCKED - GAMERSCORE - DESCRIPTION - UNLOCK DATE/TIME) from
the profile's achievements.log; written again as the game closes.
test_achievements_report.py takes the code (under_test.inc).
*/

#include "harness.h"
#include <stdarg.h>
#include <wchar.h>
#include <sys/stat.h>
#include <unistd.h>

static void mkdir_p(char const *path) { mkdir(path, 0700); }

typedef unsigned short word;
#define MAXIMUM_FILENAME_LENGTH 255
#define MAXIMUM_PLAYER_PROFILE_NAME_LENGTH 12
#define NUMBEROF(array) (sizeof(array) / sizeof((array)[0]))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define csstrncpy strncpy
#define csmemset memset
#define _error_silent 0
#define error(kind, ...) ((void)0)
#define ACHIEVEMENTS_LOG_NAME "achievements.log"
#define FILETIME_UNIX_EPOCH 116444736000000000ULL

struct player_profile { wchar_t player_name[MAXIMUM_PLAYER_PROFILE_NAME_LENGTH]; };

/* the profiles: their names and folders (the logs' are this test's) */
static struct { long index; wchar_t const *name; } profiles[4];
static short profile_count;
static char folder[256];
static boolean achievements_enabled = TRUE;

static boolean achievements_on(void) { return achievements_enabled; }
static void player_profiles_enumerate_available_to_local_player_index(short local, word *count, long *indices,
	boolean defaults)
{
	short index;

	(void)local; (void)defaults;
	for (index = 0; index < profile_count && index < (short)*count; index++)
		indices[index] = profiles[index].index;
	*count = (word)index;
}
static boolean player_profile_get(long index, struct player_profile *profile)
{
	short entry;

	for (entry = 0; entry < profile_count; entry++)
	{
		if (profiles[entry].index == index)
		{
			wcsncpy(profile->player_name, profiles[entry].name, MAXIMUM_PLAYER_PROFILE_NAME_LENGTH - 1);
			return TRUE;
		}
	}
	return FALSE;
}
static boolean player_profile_get_enclosing_directory_path(long index, char *path)
{
	snprintf(path, MAXIMUM_FILENAME_LENGTH, "%s/p%ld/", folder, index & 0xFF);
	return TRUE;
}
static long achievements_name_utf8(wchar_t const *name, char *text, long size)
{
	long length = 0;

	while (name[length] && length < size - 1 && length < MAXIMUM_PLAYER_PROFILE_NAME_LENGTH)
	{
		text[length] = (char)name[length];
		length++;
	}
	text[length] = 0;
	return length;
}

/* the reports written: their files' names and texts */
static char written_names[8][128];
static char written_texts[8][16384];
static int written_count;
static int platform_achievements_report_write(char const *name, char const *text, unsigned long length)
{
	if (written_count < 8 && length < sizeof(written_texts[0]))
	{
		snprintf(written_names[written_count], sizeof(written_names[0]), "%s", name);
		memcpy(written_texts[written_count], text, length);
		written_texts[written_count][length] = 0;
	}
	written_count++;
	return 1;
}
static void (*exit_procedure)(void);
#define atexit(procedure) (exit_procedure = (procedure), 0)

#include "under_test.inc"

/* a record of a profile's log: the achievement's number, 0, a FILETIME */
static void logged(long index, long number, unsigned long long unix_time)
{
	char path[512];
	unsigned char record[16] = {0};
	unsigned long long when = FILETIME_UNIX_EPOCH + unix_time * 10000000ULL;
	FILE *file;
	int byte_index;

	snprintf(path, sizeof(path), "%s/p%ld", folder, index & 0xFF);
	mkdir_p(path);
	strcat(path, "/achievements.log");
	for (byte_index = 0; byte_index < 4; byte_index++)
		record[byte_index] = (unsigned char)(number >> (8 * byte_index));
	for (byte_index = 0; byte_index < 8; byte_index++)
		record[8 + byte_index] = (unsigned char)(when >> (8 * byte_index));
	file = fopen(path, "ab");
	fwrite(record, sizeof(record), 1, file);
	fclose(file);
}

/* (this run's folder removed as it ends, the profiles' logs in it) */
static void folder_remove(void)
{
	char path[512];
	long index;

	for (index = 1; index <= 3; index++)
	{
		snprintf(path, sizeof(path), "%s/p%ld/achievements.log", folder, index);
		remove(path);
		snprintf(path, sizeof(path), "%s/p%ld", folder, index);
		rmdir(path);
	}
	rmdir(folder);
}

static char const *line_of(char const *text, char const *start)
{
	char const *found = strstr(text, start);

	return found ? found : "";
}

int main(int argc, char **argv)
{
	char const *case_name = argv[1];
	char expected[256];
	struct tm *local;
	time_t when = 1766500000;

	(void)argc;
	snprintf(folder, sizeof(folder), "%s", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	snprintf(folder + strlen(folder), sizeof(folder) - strlen(folder), "/achievements_report_%ld", (long)getpid());
	mkdir_p(folder);
	exit_procedure = NULL;
	{
#undef atexit
		atexit(folder_remove);
	}
	profiles[0].index = 0x80000001; profiles[0].name = L"OBSIDIAN";
	profiles[1].index = 0x80000002; profiles[1].name = L"A:B*C?.";
	/* (an index whose profile does not read: no report) */
	profiles[2].index = 0x00000003; profiles[2].name = L"Broken";
	profile_count = 3;
	logged(1, 1, (unsigned long long)when);
	logged(1, 13, (unsigned long long)when + 60);
	/* (a level finished, not an achievement; and 1 again, later: its first counts) */
	logged(1, 100 + 4 * 2 + 3, (unsigned long long)when);
	logged(1, 1, (unsigned long long)when + 3600);
	achievements_report("game opened");
	CASE("files")
	{
		CHECK(written_count == 2, "%d reports written", written_count);
		CHECK(!strcmp(written_names[0], "OBSIDIAN-Halo Combat Evolved.txt"), "named %s", written_names[0]);
		CHECK(!strcmp(written_names[1], "A_B_C__-Halo Combat Evolved.txt"), "named %s", written_names[1]);
	}
	CASE("list")
	{
		char const *text = written_texts[0];
		long lines = 0;
		char const *cursor;

		local = localtime(&when);
		strftime(expected, sizeof(expected), "Pillar of Autumn - UNLOCKED - 25 - Finish the first mission of the "
			"Campaign on any difficulty. - %Y-%m-%d %H:%M:%S\r\n", local);
		CHECK(!strncmp(line_of(text, "Pillar of Autumn - "), expected, strlen(expected)), "%s", line_of(text, "Pillar"));
		CHECK(!strncmp(line_of(text, "Halo - "), "Halo - LOCKED - 25 - Finish the second mission of the Campaign on "
			"any difficulty. - N/A\r\n", 80), "%s", line_of(text, "Halo - "));
		CHECK(strstr(text, "Living Legend - UNLOCKED - 50 - "), "Living Legend not unlocked");
		CHECK(strstr(text, "NAME - LOCKED/UNLOCKED - GAMERSCORE - DESCRIPTION - UNLOCK DATE/TIME\r\n"), "no heading");
		for (cursor = strstr(text, "UNLOCK DATE/TIME\r\n"); cursor && (cursor = strstr(cursor + 1, "\r\n")); )
			if (cursor[2]) lines++;
		CHECK(lines == 37, "%ld achievements listed", lines);
	}
	CASE("header")
	{
		char const *text = written_texts[0];

		CHECK(strstr(text, "Gamertag: OBSIDIAN\r\nGame: Halo: Combat Evolved\r\n"), "header: %.80s", text);
		CHECK(strstr(text, "Achievements unlocked: 2 of 37\r\n"), "count wrong");
		CHECK(strstr(text, "Gamerscore: 75 of 780\r\n"), "gamerscore wrong");
		CHECK(strstr(text, "(game opened)\r\n"), "reason not given");
		CHECK(strstr(written_texts[1], "Achievements unlocked: 0 of 37\r\n"), "an empty profile's count wrong");
	}
	CASE("closed")
	{
		CHECK(exit_procedure != NULL, "not written as the game closes");
		exit_procedure();
		CHECK(written_count == 4 && strstr(written_texts[2], "(game closed)\r\n") &&
			strstr(written_texts[2], "Achievements unlocked: 2 of 37\r\n"), "closing's reports wrong");
	}
	CASE("off")
	{
		written_count = 0;
		achievements_enabled = FALSE;
		achievements_report("achievement unlocked");
		CHECK(written_count == 0, "written with the achievements off");
	}
	return 0;
}
