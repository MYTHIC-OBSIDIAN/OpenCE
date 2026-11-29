/*
WIN32_ICON.C

An icon of the player's own for halo.exe: halo.ico next to it, put in place
of the executable's own (port/windows/halo.rc's), which Explorer, the
taskbar and the game's window show. The repository and the releases keep
their own icon; a picture the player has is theirs to use on their machine.

At start-up (sdl_platform.c), when halo.ico is there and is not yet in this
halo.exe (halo.ico.applied, the sizes and times of both when it last was),
a copy of halo.exe takes it as its icons (UpdateResource), and the copy
takes the running one's place, which becomes halo.exe.old (as the
self-updater does: updater.c deletes it at the next start). The game shows
it from the next start; an update's new halo.exe takes it again the same
way. Without halo.ico nothing changes.
*/

#include <windows.h>
#include <stdio.h>
#include <string.h>

void platform_log(const char *format, ...);

#pragma pack(push, 1)
struct icon_file_entry
{
	BYTE width, height, colors, reserved;
	WORD planes, bit_count;
	DWORD size, offset;
};

struct icon_group_entry
{
	BYTE width, height, colors, reserved;
	WORD planes, bit_count;
	DWORD size;
	WORD id;
};
#pragma pack(pop)

#define MAXIMUM_ICON_IMAGES 32
#define MAXIMUM_ICON_FILE_SIZE (8 * 1024 * 1024)

/* the existing icons' resources: their language and names */
struct icon_resources
{
	WORD language;
	int have_language;
	WORD ids[256];
	int id_count;
};

static BOOL CALLBACK icon_group_language(HMODULE module, LPCWSTR type, LPCWSTR name, WORD language, LONG_PTR data)
{
	struct icon_resources *resources = (struct icon_resources *)data;

	(void)module; (void)type; (void)name;
	if (!resources->have_language)
	{
		resources->language = language;
		resources->have_language = 1;
	}
	return TRUE;
}

static BOOL CALLBACK icon_group_name(HMODULE module, LPCWSTR type, LPWSTR name, LONG_PTR data)
{
	/* (the first group, which Windows shows: halo.rc's 1) */
	EnumResourceLanguagesW(module, type, name, icon_group_language, data);
	return FALSE;
}

static BOOL CALLBACK icon_image_name(HMODULE module, LPCWSTR type, LPWSTR name, LONG_PTR data)
{
	struct icon_resources *resources = (struct icon_resources *)data;

	(void)module; (void)type;
	if (IS_INTRESOURCE(name) && resources->id_count < (int)(sizeof(resources->ids) / sizeof(*resources->ids)))
		resources->ids[resources->id_count++] = (WORD)(ULONG_PTR)name;
	return TRUE;
}

/* a file's size and last write time, as text */
static int icon_file_stamp(const wchar_t *path, char *text, size_t size)
{
	WIN32_FILE_ATTRIBUTE_DATA data;

	if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data))
		return 0;
	_snprintf(text, size, "%lu:%lu:%lu:%lu", (unsigned long)data.nFileSizeHigh, (unsigned long)data.nFileSizeLow,
		(unsigned long)data.ftLastWriteTime.dwHighDateTime, (unsigned long)data.ftLastWriteTime.dwLowDateTime);
	text[size - 1] = 0;
	return 1;
}

static int icon_stamp(const wchar_t *exe, const wchar_t *ico, char *text, size_t size)
{
	char exe_stamp[96], ico_stamp[96];

	if (!icon_file_stamp(exe, exe_stamp, sizeof(exe_stamp)) || !icon_file_stamp(ico, ico_stamp, sizeof(ico_stamp)))
		return 0;
	_snprintf(text, size, "%s %s", exe_stamp, ico_stamp);
	text[size - 1] = 0;
	return 1;
}

/* the whole of a file, at most limit bytes (free it) */
static unsigned char *icon_read_file(const wchar_t *path, DWORD limit, DWORD *size)
{
	HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	unsigned char *data = NULL;
	DWORD length, got = 0;

	if (file == INVALID_HANDLE_VALUE)
		return NULL;
	length = GetFileSize(file, NULL);
	if (length != INVALID_FILE_SIZE && length > 0 && length <= limit)
	{
		data = (unsigned char *)HeapAlloc(GetProcessHeap(), 0, length);
		if (data && (!ReadFile(file, data, length, &got, NULL) || got != length))
		{
			HeapFree(GetProcessHeap(), 0, data);
			data = NULL;
		}
	}
	CloseHandle(file);
	*size = got;
	return data;
}

/* the .ico's images put in path's executable as its icons (group 1, in the
existing icons' language, the existing images deleted): 1, else 0 */
static int icon_update_executable(const wchar_t *path, const unsigned char *ico, DWORD ico_size)
{
	struct icon_resources resources;
	struct icon_group_entry group[MAXIMUM_ICON_IMAGES];
	unsigned char group_data[6 + sizeof(group)];
	const struct icon_file_entry *entries;
	WORD count, index;
	HMODULE module;
	HANDLE update;
	int index_old, ok = 1;

	if (ico_size < 6 || ico[0] || ico[1] || ico[2] != 1 || ico[3])
	{
		platform_log("icon: halo.ico is not an icon file");
		return 0;
	}
	count = (WORD)(ico[4] | ico[5] << 8);
	if (!count || count > MAXIMUM_ICON_IMAGES || 6 + count * sizeof(struct icon_file_entry) > ico_size)
	{
		platform_log("icon: halo.ico has %u images (1 to %d)", (unsigned)count, MAXIMUM_ICON_IMAGES);
		return 0;
	}
	entries = (const struct icon_file_entry *)(ico + 6);
	for (index = 0; index < count; index++)
	{
		if (!entries[index].size || entries[index].offset > ico_size ||
			entries[index].size > ico_size - entries[index].offset)
		{
			platform_log("icon: halo.ico's image %u runs past its end", (unsigned)index + 1);
			return 0;
		}
	}

	memset(&resources, 0, sizeof(resources));
	resources.language = MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US);
	module = LoadLibraryExW(path, NULL, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
	if (module)
	{
		EnumResourceNamesW(module, (LPCWSTR)RT_GROUP_ICON, icon_group_name, (LONG_PTR)&resources);
		EnumResourceNamesW(module, (LPCWSTR)RT_ICON, icon_image_name, (LONG_PTR)&resources);
		FreeLibrary(module);
	}

	update = BeginUpdateResourceW(path, FALSE);
	if (!update)
	{
		platform_log("icon: could not open the copy of halo.exe (error %lu)", (unsigned long)GetLastError());
		return 0;
	}
	for (index_old = 0; index_old < resources.id_count; index_old++)
		UpdateResourceW(update, (LPCWSTR)RT_ICON, MAKEINTRESOURCEW(resources.ids[index_old]), resources.language, NULL, 0);
	for (index = 0; index < count && ok; index++)
	{
		group[index].width = entries[index].width;
		group[index].height = entries[index].height;
		group[index].colors = entries[index].colors;
		group[index].reserved = 0;
		group[index].planes = entries[index].planes;
		group[index].bit_count = entries[index].bit_count;
		group[index].size = entries[index].size;
		group[index].id = (WORD)(index + 1);
		ok = UpdateResourceW(update, (LPCWSTR)RT_ICON, MAKEINTRESOURCEW(index + 1), resources.language,
			(LPVOID)(ico + entries[index].offset), entries[index].size) != 0;
	}
	if (ok)
	{
		group_data[0] = 0; group_data[1] = 0; group_data[2] = 1; group_data[3] = 0;
		group_data[4] = (unsigned char)count; group_data[5] = (unsigned char)(count >> 8);
		memcpy(group_data + 6, group, count * sizeof(*group));
		ok = UpdateResourceW(update, (LPCWSTR)RT_GROUP_ICON, MAKEINTRESOURCEW(1), resources.language,
			group_data, (DWORD)(6 + count * sizeof(*group))) != 0;
	}
	if (!ok)
	{
		platform_log("icon: could not put the icon in the copy of halo.exe (error %lu)", (unsigned long)GetLastError());
		EndUpdateResourceW(update, TRUE);
		return 0;
	}
	if (!EndUpdateResourceW(update, FALSE))
	{
		platform_log("icon: could not write the copy of halo.exe (error %lu)", (unsigned long)GetLastError());
		return 0;
	}
	return 1;
}

/* Explorer told that icons changed, so that it shows the new one */
static void icon_tell_explorer(void)
{
	typedef void (WINAPI *change_notify)(LONG, UINT, LPCVOID, LPCVOID);
	HMODULE shell = LoadLibraryW(L"shell32.dll");
	change_notify notify;

	if (!shell)
		return;
	notify = (change_notify)(void (*)(void))GetProcAddress(shell, "SHChangeNotify");
	if (notify)
		notify(0x08000000L /* SHCNE_ASSOCCHANGED */, 0 /* SHCNF_IDLIST */, NULL, NULL);
	FreeLibrary(shell);
}

/* at start-up (sdl_platform.c): halo.ico, when it is there and new, put in
halo.exe for its next start */
void exe_icon_start(void)
{
	wchar_t exe[MAX_PATH], directory[MAX_PATH], ico[MAX_PATH], stamp_path[MAX_PATH], copy[MAX_PATH], old[MAX_PATH];
	char stamp[256], applied[256];
	wchar_t *slash;
	unsigned char *data;
	DWORD length, size, got;
	HANDLE file;

	length = GetModuleFileNameW(NULL, exe, MAX_PATH);
	if (!length || length >= MAX_PATH)
		return;
	wcscpy(directory, exe);
	slash = wcsrchr(directory, L'\\');
	if (!slash)
		return;
	*slash = 0;
	_snwprintf(ico, MAX_PATH, L"%ls\\halo.ico", directory); ico[MAX_PATH - 1] = 0;
	_snwprintf(stamp_path, MAX_PATH, L"%ls\\halo.ico.applied", directory); stamp_path[MAX_PATH - 1] = 0;
	_snwprintf(copy, MAX_PATH, L"%ls.icon", exe); copy[MAX_PATH - 1] = 0;
	_snwprintf(old, MAX_PATH, L"%ls.old", exe); old[MAX_PATH - 1] = 0;
	if (GetFileAttributesW(ico) == INVALID_FILE_ATTRIBUTES || !icon_stamp(exe, ico, stamp, sizeof(stamp)))
		return;

	/* (in this halo.exe already: the stamp of when it was put in) */
	memset(applied, 0, sizeof(applied));
	file = CreateFileW(stamp_path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
	if (file != INVALID_HANDLE_VALUE)
	{
		ReadFile(file, applied, sizeof(applied) - 1, &got, NULL);
		CloseHandle(file);
		if (!strcmp(applied, stamp))
			return;
	}

	data = icon_read_file(ico, MAXIMUM_ICON_FILE_SIZE, &size);
	if (!data)
	{
		platform_log("icon: could not read halo.ico");
		return;
	}
	DeleteFileW(copy);
	if (!CopyFileW(exe, copy, FALSE))
	{
		platform_log("icon: could not copy halo.exe (error %lu): is the game's folder read-only?",
			(unsigned long)GetLastError());
		HeapFree(GetProcessHeap(), 0, data);
		return;
	}
	if (!icon_update_executable(copy, data, size))
	{
		DeleteFileW(copy);
		HeapFree(GetProcessHeap(), 0, data);
		return;
	}
	HeapFree(GetProcessHeap(), 0, data);

	/* (the running one aside, as the self-updater puts it: Windows lets a
	running program's file be renamed, not written) */
	DeleteFileW(old);
	if (!MoveFileExW(exe, old, MOVEFILE_REPLACE_EXISTING))
	{
		platform_log("icon: could not move halo.exe aside (error %lu)", (unsigned long)GetLastError());
		DeleteFileW(copy);
		return;
	}
	if (!MoveFileExW(copy, exe, MOVEFILE_REPLACE_EXISTING))
	{
		platform_log("icon: could not put the new halo.exe in place (error %lu)", (unsigned long)GetLastError());
		MoveFileExW(old, exe, MOVEFILE_REPLACE_EXISTING);
		DeleteFileW(copy);
		return;
	}
	if (icon_stamp(exe, ico, stamp, sizeof(stamp)))
	{
		file = CreateFileW(stamp_path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_HIDDEN, NULL);
		if (file != INVALID_HANDLE_VALUE)
		{
			WriteFile(file, stamp, (DWORD)strlen(stamp), &got, NULL);
			CloseHandle(file);
		}
	}
	icon_tell_explorer();
	platform_log("icon: halo.ico put in halo.exe: the game shows it from its next start");
}
