/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2007-2008 Kristian Duske
Copyright (C) 2010-2014 QuakeSpasm developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include "quakedef.h"
extern cvar_t sv_autosave, sv_autosave_interval;
#include "q_ctype.h"
#include "json.h"
#include "savegame_dialect.h"
#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifndef _WIN32
#include <dirent.h>
#else
#include <windows.h>
#endif

extern cvar_t pausable;
extern cvar_t nomonsters;
extern cvar_t autoload;
extern cvar_t autofastload;
extern cvar_t cl_topcolor;
extern cvar_t cl_bottomcolor;

int current_skill;

void Mod_Print (void);

#define MIN_BSP_MAP_SIZE (32 * 1024)

/*
==================
Host_Quit_f
==================
*/
void Host_Quit_f (void)
{
	if (key_dest != key_console && cls.state != ca_dedicated)
	{
		M_Menu_Quit_f ();
		return;
	}
	CL_Disconnect ();
	Host_ShutdownServer (false);

	Sys_Quit ();
}

//==============================================================================
// johnfitz -- extramaps management
//==============================================================================

/*
==================
FileList_AddEx

Like FileList_Add, but allocates extrabytes of zeroed payload behind the
item and returns it (also when the name was already in the list)
==================
*/
static filelist_item_t *FileList_AddEx (const char *name, size_t extrabytes, filelist_item_t **list)
{
	filelist_item_t *item, *cursor, *prev;

	// return existing entry for duplicates
	for (item = *list; item; item = item->next)
	{
		if (!strcmp (name, item->name))
			return item;
	}

	item = (filelist_item_t *)Mem_Alloc (sizeof (filelist_item_t) + extrabytes);
	q_strlcpy (item->name, name, sizeof (item->name));

	// insert each entry in alphabetical order
	if (*list == NULL || q_strcasecmp (item->name, (*list)->name) < 0) // insert at front
	{
		item->next = *list;
		*list = item;
	}
	else // insert later
	{
		prev = *list;
		cursor = (*list)->next;
		while (cursor && (q_strcasecmp (item->name, cursor->name) > 0))
		{
			prev = cursor;
			cursor = cursor->next;
		}
		item->next = prev->next;
		prev->next = item;
	}

	return item;
}

/*
==================
FileList_Add
==================
*/
static void FileList_Add (const char *name, filelist_item_t **list)
{
	FileList_AddEx (name, 0, list);
}

static void FileList_Clear (filelist_item_t **list)
{
	filelist_item_t *blah;

	while (*list)
	{
		blah = (*list)->next;
		Mem_Free (*list);
		*list = blah;
	}
}

static void FileList_Init (char *path, char *ext, filelist_item_t **list)
{
	char		  filestring[MAX_OSPATH];
	char		  filename[32];
	findfile_t	 *find;
	searchpath_t *search;
	searchpath_t  legacy_saves;
	qboolean	  have_legacy_saves = !strcmp (ext, "sav") && COM_GetLegacySaveDir (legacy_saves.filename, sizeof (legacy_saves.filename));

	legacy_saves.next = com_searchpaths;

	for (search = have_legacy_saves ? &legacy_saves : com_searchpaths; search; search = search->next)
	{
		if (*search->filename) // directory
		{
			q_snprintf (filestring, sizeof (filestring), "%s/%s", search->filename, path);
			for (find = Sys_FindFirst (filestring, ext); find; find = Sys_FindNext (find))
			{
				if (find->attribs & FA_DIRECTORY)
					continue;
				COM_StripExtension (find->name, filename, sizeof (filename));
				FileList_Add (filename, list);
			}
			if (!strcmp (ext, "sav") && search != &legacy_saves) // legacy saves, then only the active game directory
				break;
		}
	}
}

/*
==================
RightPad
==================
*/
static const char *RightPad (const char *str, size_t minlen, char c)
{
	static char buf[1024];
	size_t		len = strlen (str);

	minlen = q_min (minlen, sizeof (buf) - 1);
	if (len >= minlen)
		return str;

	memcpy (buf, str, len);
	for (; len < minlen; len++)
		buf[len] = c;
	buf[len] = '\0';

	return buf;
}

filelist_item_t			*extralevels;
static filelist_item_t **extralevels_sorted;
static size_t			 maxlevelnamelen;

static SDL_Thread	  *extralevels_parsing_thread;
static atomic_uint32_t extralevels_cancel_parsing;

/*
==================
ExtraMaps_Categorize
==================
*/
static maptype_t ExtraMaps_Categorize (const char *name, const searchpath_t *source)
{
	size_t	  len = strlen (name);
	maptype_t base;
	qboolean  is_start, is_end, is_dm;

	if (!source)
	{
		switch (name[0])
		{
		case 'd':
			if (name[1] == 'm')
				return MAPTYPE_ID_DM;
			break;
		case 's':
			if (!strcmp (name + 1, "tart"))
				return MAPTYPE_ID_START;
			break;
		case 'e':
			if (name[1] >= '1' && name[1] <= '4')
				return MAPTYPE_ID_EP1_LEVEL + (name[1] - '1');
			if (!strcmp (name + 1, "nd"))
				return MAPTYPE_ID_END;
			break;
		default:
			break;
		}
		return MAPTYPE_ID_LEVEL;
	}

	is_start = (len >= 5 && (!memcmp (name + len - 5, "start", 5) || !memcmp (name, "start", 5) || !memcmp (name + len - 5, "intro", 5)));
	is_end = (len >= 3 && !memcmp (name + len - 3, "end", 3));
	while (len > 0 && (unsigned int)(name[len - 1] - '0') <= 9)
		len--;
	is_dm = (len >= 2 && !memcmp (name + len - 2, "dm", 2));

	if (source->path_id != com_searchpaths->path_id)
	{
		if (is_start)
			return MAPTYPE_CUSTOM_ID_START;
		if (is_end)
			return MAPTYPE_CUSTOM_ID_END;
		if (is_dm)
			return MAPTYPE_CUSTOM_ID_DM;
		return MAPTYPE_CUSTOM_ID_LEVEL;
	}

	base = *source->filename ? MAPTYPE_CUSTOM_MOD_START : MAPTYPE_MOD_START;
	if (is_start)
		return base + MAPTYPE_CUSTOM_MOD_START;
	if (is_end)
		return base + MAPTYPE_CUSTOM_MOD_END;
	if (is_dm)
		return base + MAPTYPE_CUSTOM_MOD_DM;
	return base + MAPTYPE_CUSTOM_MOD_LEVEL;
}

typedef struct levelinfo_s
{
	atomic_uint32_t type;
	atomic_ptr_t	message;
} levelinfo_t;

/*
==================
ExtraMaps_GetInfo
==================
*/
static const levelinfo_t *ExtraMaps_GetInfo (const filelist_item_t *item)
{
	return (const levelinfo_t *)(item + 1);
}

/*
==================
ExtraMaps_GetType
==================
*/
maptype_t ExtraMaps_GetType (const filelist_item_t *item)
{
	const levelinfo_t *info = ExtraMaps_GetInfo (item);
	return Atomic_LoadUInt32 ((atomic_uint32_t *)&info->type);
}

/*
==================
ExtraMaps_GetMessage
==================
*/
const char *ExtraMaps_GetMessage (const filelist_item_t *item)
{
	const levelinfo_t *info = ExtraMaps_GetInfo (item);
	return (const char *)Atomic_LoadPtr ((atomic_ptr_t *)&info->message);
}

/*
==================
ExtraMaps_IsStart
==================
*/
qboolean ExtraMaps_IsStart (maptype_t type)
{
	return type == MAPTYPE_CUSTOM_MOD_START || type == MAPTYPE_MOD_START || type == MAPTYPE_CUSTOM_ID_START || type == MAPTYPE_ID_START;
}

/*
==================
ExtraMaps_NextLevel

Iterates the playable levels in display order; start with *index = 0.
==================
*/
filelist_item_t *ExtraMaps_NextLevel (int *index)
{
	filelist_item_t *item;

	if (!extralevels_sorted)
		return NULL;

	// the description parser can turn entries into MAPTYPE_BMODEL after sorting
	while ((item = extralevels_sorted[*index]) != NULL)
	{
		++*index;
		if (ExtraMaps_GetType (item) < MAPTYPE_BMODEL)
			return item;
	}

	return NULL;
}

/*
==================
ExtraMaps_Match
==================
*/
qboolean ExtraMaps_Match (const filelist_item_t *item, const char *substr)
{
	const char *message;

	if (!substr || !*substr || q_strcasestr (item->name, substr))
		return true;

	message = ExtraMaps_GetMessage (item);
	return message && q_strcasestr (message, substr);
}

/*
==================
ExtraMaps_Sort
==================
*/
static void ExtraMaps_Sort (void)
{
	int				 counts[MAPTYPE_COUNT];
	int				 i, sum;
	filelist_item_t *item;

	memset (counts, 0, sizeof (counts));
	for (item = extralevels; item; item = item->next)
		counts[ExtraMaps_GetType (item)]++;

	for (i = sum = 0; i < MAPTYPE_COUNT; i++)
	{
		int tmp = counts[i];
		counts[i] = sum;
		sum += tmp;
	}
	sum++; // NULL terminator

	extralevels_sorted = (filelist_item_t **)Mem_Realloc (extralevels_sorted, sizeof (*extralevels_sorted) * sum);

	for (item = extralevels; item; item = item->next)
		extralevels_sorted[counts[ExtraMaps_GetType (item)]++] = item;
	extralevels_sorted[sum - 1] = NULL;
}

/*
==================
ExtraMaps_Add
==================
*/
static void ExtraMaps_Add (const char *name, const searchpath_t *source)
{
	filelist_item_t *item;
	levelinfo_t		*info;

	// ignore duplicates so the first (highest priority) searchpath determines the type
	for (item = extralevels; item; item = item->next)
		if (!strcmp (name, item->name))
			return;

	item = FileList_AddEx (name, sizeof (levelinfo_t), &extralevels);
	info = (levelinfo_t *)(item + 1);
	Atomic_StoreUInt32 (&info->type, ExtraMaps_Categorize (name, source));
	maxlevelnamelen = q_max (maxlevelnamelen, strlen (name));
}

/*
==================
ExtraMaps_ParseDescriptions
==================
*/
static int ExtraMaps_ParseDescriptions (void *unused)
{
	char buf[1024];
	int	 i;

	for (i = 0; extralevels_sorted[i]; i++)
	{
		filelist_item_t *item = extralevels_sorted[i];
		levelinfo_t		*info = (levelinfo_t *)(item + 1);
		char			*message = NULL;

		if (Atomic_LoadUInt32 (&extralevels_cancel_parsing))
			return 1;

		if (!Mod_LoadMapDescription (buf, sizeof (buf), item->name))
			Atomic_StoreUInt32 (&info->type, MAPTYPE_BMODEL);
		if (buf[0])
		{
			message = (char *)Mem_Alloc (strlen (buf) + 1);
			strcpy (message, buf);
		}
		Atomic_StorePtr (&info->message, message ? message : (char *)"");
	}

	return 0;
}

/*
==================
ExtraMaps_WaitForParsingThread
==================
*/
static void ExtraMaps_WaitForParsingThread (void)
{
	if (extralevels_parsing_thread)
	{
		SDL_WaitThread (extralevels_parsing_thread, NULL);
		extralevels_parsing_thread = NULL;
		Atomic_StoreUInt32 (&extralevels_cancel_parsing, 0);
	}
}

/*
==================
ExtraMaps_Init
==================
*/
void ExtraMaps_Init (void)
{
	char		  mapname[32];
	char		  ignorepakdir[32];
	searchpath_t *search;
	pack_t		 *pak;
	int			  i;

	// we don't want the maps in the id1 pakfiles to be
	// categorized as custom levels
	q_snprintf (ignorepakdir, sizeof (ignorepakdir), "/%s/", GAMENAME);

	for (search = com_searchpaths; search; search = search->next)
	{
		if (*search->filename) // directory
		{
			char		dir[MAX_OSPATH];
			findfile_t *find;

			q_snprintf (dir, sizeof (dir), "%s/maps", search->filename);
			for (find = Sys_FindFirst (dir, "bsp"); find; find = Sys_FindNext (find))
			{
				if (find->attribs & FA_DIRECTORY)
					continue;
				COM_StripExtension (find->name, mapname, sizeof (mapname));
				ExtraMaps_Add (mapname, search);
			}
		}
		else // pakfile
		{
			qboolean isbase = (strstr (search->pack->filename, ignorepakdir) != NULL);
			for (i = 0, pak = search->pack; i < pak->numfiles; i++)
			{
				if (pak->files[i].filelen > MIN_BSP_MAP_SIZE &&	 // don't list files under 32k (ammo boxes etc)
					!strncmp (pak->files[i].name, "maps/", 5) && // don't list files outside of maps/
					!strchr (pak->files[i].name + 5, '/') &&	 // don't list files in subdirectories
					!strcmp (COM_FileGetExtension (pak->files[i].name), "bsp"))
				{
					COM_StripExtension (pak->files[i].name + 5, mapname, sizeof (mapname));
					ExtraMaps_Add (mapname, isbase ? NULL : search);
				}
			}
		}
	}

	ExtraMaps_Sort ();

	Atomic_StoreUInt32 (&extralevels_cancel_parsing, 0);
	extralevels_parsing_thread = SDL_CreateThread (ExtraMaps_ParseDescriptions, "Map parser", NULL);
}

/*
==================
ExtraMaps_Clear
==================
*/
void ExtraMaps_Clear (void)
{
	filelist_item_t *item;

	Atomic_StoreUInt32 (&extralevels_cancel_parsing, 1);
	ExtraMaps_WaitForParsingThread ();

	maxlevelnamelen = 0;
	for (item = extralevels; item; item = item->next)
	{
		levelinfo_t *info = (levelinfo_t *)(item + 1);
		char		*message = (char *)Atomic_LoadPtr (&info->message);
		if (message && *message)
			Mem_Free (message);
	}

	FileList_Clear (&extralevels);
}

/*
==================
ExtraMaps_ShutDown
==================
*/
void ExtraMaps_ShutDown (void)
{
	ExtraMaps_Clear ();
}

void ExtraMaps_NewGame (void)
{
	ExtraMaps_Clear ();
	ExtraMaps_Init ();
}

/*
==================
Host_Maps_f
==================
*/
static void Host_Maps_f (void)
{
	int				 i, j;
	filelist_item_t *item;
	const char		*desc;
	const qboolean	 active_only = !q_strcasecmp (Cmd_Argv (0), "maps_mod");
	const char		*substr = Cmd_Argc () >= 2 ? Cmd_Argv (1) : NULL;
	char			 buf[256], buf2[256];
	char			 padchar = '.' - 0x80; // same bits as ('.' | 0x80) without truncating a constant
	size_t			 ofsdesc = maxlevelnamelen + 2;

	for (j = 0, i = 0; (item = ExtraMaps_NextLevel (&j)) != NULL;)
	{
		const maptype_t type = ExtraMaps_GetType (item);
		if (type >= MAPTYPE_ID_START || (active_only && type >= MAPTYPE_CUSTOM_ID_START) ||
			!ExtraMaps_Match (item, substr))
			continue;
		desc = ExtraMaps_GetMessage (item);
		if (!desc)
			desc = "";
		if (substr && *substr)
		{
			const char *tinted_name = COM_TintSubstring (item->name, substr, buf, sizeof (buf));
			const char *tinted_desc = COM_TintSubstring (desc, substr, buf2, sizeof (buf2));
			if (*desc)
				Con_SafePrintf ("   %s%c%s\n", RightPad (tinted_name, ofsdesc, padchar), padchar, tinted_desc);
			else
				Con_SafePrintf ("   %s\n", tinted_name);
		}
		else
		{
			if (*desc)
				Con_SafePrintf ("   %s%c%s\n", RightPad (item->name, ofsdesc, padchar), padchar, desc);
			else
				Con_SafePrintf ("   %s\n", item->name);
		}
		i++;
	}

	if (substr && *substr)
	{
		if (i)
			Con_SafePrintf ("%i map%s containing \"%s\"\n", i, i == 1 ? "" : "s", substr);
		else
			Con_SafePrintf ("no maps found containing \"%s\"\n", substr);
	}
	else
	{
		if (i)
			Con_SafePrintf ("%i map%s\n", i, i == 1 ? "" : "s");
		else
			Con_SafePrintf ("no maps found\n");
	}
}

//==============================================================================
// johnfitz -- modlist management
//==============================================================================

filelist_item_t *modlist;

typedef struct modinfo_s
{
	char full_name[64]; // friendly display name, empty if unknown
} modinfo_t;

// friendly names for well-known game dirs without metadata of their own (from Ironwail)
// clang-format off
static const char *const knownmods[][2] = {
	{"id1",			"Quake"},
	{"hipnotic",	"Scourge of Armagon"},
	{"rogue",		"Dissolution of Eternity"},
	{"dopa",		"Dimension of the Past"},
	{"mg1",			"Dimension of the Machine"},
	{"mg3",			"Dawn of the Machine"},
	{"q64",			"Quake (Nintendo 64)"},
	{"ctf",			"Capture The Flag"},
	{"udob",		"Underdark Overbright"},
	{"ad",			"Arcane Dimensions"},
	{"alk",			"Alkaline"},
};
// clang-format on

/*
==================
Modlist_GetFullName

Returns the friendly display name for a mod list entry, or NULL
==================
*/
const char *Modlist_GetFullName (const filelist_item_t *item)
{
	const modinfo_t *info = (const modinfo_t *)(item + 1);
	size_t			 i;

	if (info->full_name[0])
	{
		// the rerelease mapdb.json uses localization keys like $m_quake; resolve
		// them here since the loc files aren't loaded yet when the list is built
		if (info->full_name[0] == '$')
		{
			const char *value = LOC_GetRawString (info->full_name);
			if (value)
				return value;
		}
		else
			return info->full_name;
	}
	for (i = 0; i < countof (knownmods); i++)
		if (!q_strcasecmp (item->name, knownmods[i][0]))
			return knownmods[i][1];
	return NULL;
}

/*
==================
Modlist_SetNameFromMapDB

Takes the display name from a mapdb.json episode list (from Ironwail).
Base files describe several episodes, so the dir has to match; the same
goes for Copper to avoid naming every Copper-based mod "Underdark
Overbright" when it ships Copper's mapdb.json unmodified.
==================
*/
static void Modlist_SetNameFromMapDB (modinfo_t *info, const char *mapdb, const char *name, qboolean allow_renamed)
{
	json_t *json = JSON_Parse (mapdb);
	if (!json)
		return;

	const jsonentry_t *episodes = JSON_Find (json->root, "episodes", JSON_ARRAY);
	if (episodes)
	{
		const jsonentry_t *entry;
		for (entry = episodes->firstchild; entry; entry = entry->next)
		{
			const char *mod_name = JSON_FindString (entry, "name");
			const char *mod_dir = JSON_FindString (entry, "dir");
			if (!mod_name || !mod_dir)
				continue;
			if ((!allow_renamed || !q_strcasecmp (mod_dir, "copper")) && q_strcasecmp (mod_dir, name) != 0)
				continue;
			q_strlcpy (info->full_name, mod_name, sizeof (info->full_name));
			break;
		}
	}
	JSON_Free (json);
}

static void Modlist_Add (const char *base, const char *name)
{
	if ((strlen (name) == 3) && (q_tolower (name[0]) == 'i') && (q_tolower (name[1]) == 'd') && (name[2] == '1'))
		return;
	if (COM_ModForbiddenChars (name))
		return;
	char path[MAX_OSPATH];
	int written = q_snprintf (path, sizeof (path), "%s/%s", base, name);
	if (written < 0 || (size_t)written >= sizeof (path) || !COM_IsPlayableGameDir (path))
		return;

	filelist_item_t *item = FileList_AddEx (name, sizeof (modinfo_t), &modlist);
	modinfo_t		*info = (modinfo_t *)(item + 1);

	// use the first non-empty line of a descript.ion file in the mod dir as display name
	if (!info->full_name[0])
	{
		q_snprintf (path, sizeof (path), "%s/%s/descript.ion", base, name);
		char *buf = (char *)COM_LoadMallocFile_TextMode_OSPath (path, NULL);
		if (buf)
		{
			char *description = buf;
			while (q_isspace (*description))
				++description;
			char *end = strchr (description, '\n');
			if (end)
				*end = '\0';
			q_strlcpy (info->full_name, q_strtrim (description), sizeof (info->full_name));
			Mem_Free (buf);
		}
	}

	// otherwise try a loose mapdb.json in the mod dir (Kex add-ons ship one)
	if (!info->full_name[0])
	{
		q_snprintf (path, sizeof (path), "%s/%s/mapdb.json", base, name);
		char *mapdb = (char *)COM_LoadMallocFile_TextMode_OSPath (path, NULL);
		if (mapdb)
		{
			Modlist_SetNameFromMapDB (info, mapdb, name, true);
			Mem_Free (mapdb);
		}
	}
}

static void Modlist_AddRoot (const char *base)
{
	findfile_t *find;

	for (find = Sys_FindFirst (base, NULL); find; find = Sys_FindNext (find))
	{
		if (!(find->attribs & FA_DIRECTORY))
			continue;
		if (!strcmp (find->name, ".") || !strcmp (find->name, ".."))
			continue;
		if (!q_strcasecmp (COM_FileGetExtension (find->name), "app")) // skip .app bundles on macOS
			continue;
		Modlist_Add (base, find->name);
	}
}

/*
==================
Modlist_LoadAddonsJSON

The official rerelease client keeps a catalog of the add-ons it has
downloaded in an addons.json next to them; use it for display names
(their mapdb.json sits inside the pak where the loose-file scan can't see it)
==================
*/
static void Modlist_LoadAddonsJSON (const char *base)
{
	char  path[MAX_OSPATH];
	char *text;

	if ((size_t)q_snprintf (path, sizeof (path), "%s/addons.json", base) >= sizeof (path))
		return;
	text = (char *)COM_LoadMallocFile_TextMode_OSPath (path, NULL);
	if (!text)
		return;

	json_t *json = JSON_Parse (text);
	Mem_Free (text);
	if (!json)
		return;

	const jsonentry_t *addons = JSON_Find (json->root, "addons", JSON_ARRAY);
	if (addons)
	{
		const jsonentry_t *entry;
		for (entry = addons->firstchild; entry; entry = entry->next)
		{
			const char		*gamedir = JSON_FindString (entry, "gamedir");
			const char		*name = JSON_FindString (entry, "name");
			filelist_item_t *item;
			if (!gamedir || !name)
				continue;
			for (item = modlist; item; item = item->next)
			{
				if (!q_strcasecmp (item->name, gamedir))
				{
					modinfo_t *info = (modinfo_t *)(item + 1);
					if (!info->full_name[0])
						q_strlcpy (info->full_name, name, sizeof (info->full_name));
					break;
				}
			}
		}
	}
	JSON_Free (json);
}

void Modlist_Init (void)
{
	filelist_item_t *item;
	unsigned int	 path_id;
	char			*mapdb;
	int				 i;

	for (i = 0; i < com_numbasedirs; i++)
		Modlist_AddRoot (com_basedirs[i]);

	// names from the official client's download catalog
	for (i = 0; i < com_numbasedirs; i++)
		Modlist_LoadAddonsJSON (com_basedirs[i]);

	// the rerelease describes its bundled episodes (hipnotic, rogue, dopa, mg1)
	// in a single mapdb.json inside id1, so look that one up through the searchpath
	mapdb = (char *)COM_LoadFile ("mapdb.json", &path_id);
	if (mapdb)
	{
		// Only the metadata's owning non-base directory may use a renamed-dir fallback.
		qboolean is_base = !com_base_searchpaths || path_id <= com_base_searchpaths->path_id;
		searchpath_t *search;
		for (search = com_searchpaths; search; search = search->next)
			if (search->path_id == path_id)
				break;
		for (item = modlist; item; item = item->next)
		{
			modinfo_t *info = (modinfo_t *)(item + 1);
			if (!info->full_name[0])
				Modlist_SetNameFromMapDB (info, mapdb, item->name, !is_base && search && !q_strcasecmp (search->dir, item->name));
		}
		Mem_Free (mapdb);
	}
}

void Modlist_Rebuild (void)
{
	FileList_Clear (&modlist);
	Modlist_Init ();
}

//==============================================================================
// ericw -- demo list management
//==============================================================================

filelist_item_t *demolist;

static void DemoList_Clear (void)
{
	FileList_Clear (&demolist);
}

void DemoList_Rebuild (void)
{
	DemoList_Clear ();
	DemoList_Init ();
}

void DemoList_Init (void)
{
	FileList_Init ("", "dem", &demolist);
}

//==============================================================================
// savegame list management
//==============================================================================

filelist_item_t *savelist;

static void SaveList_Clear (void)
{
	FileList_Clear (&savelist);
}

void SaveList_Rebuild (void)
{
	SaveList_Clear ();
	SaveList_Init ();
}

void SaveList_Init (void)
{
	char		dirname[MAX_OSPATH];
	char		filename[MAX_QPATH];
	char		savename[MAX_QPATH];
	findfile_t *find;

	FileList_Init ("", "sav", &savelist);

	if ((size_t)q_snprintf (dirname, sizeof (dirname), "%s/autosave", com_gamedir) < sizeof (dirname))
	{
		for (find = Sys_FindFirst (dirname, "sav"); find; find = Sys_FindNext (find))
		{
			if (find->attribs & FA_DIRECTORY)
				continue;
			COM_StripExtension (find->name, filename, sizeof (filename));
			if ((size_t)q_snprintf (savename, sizeof (savename), "autosave/%s", filename) < sizeof (savename))
				FileList_Add (savename, &savelist);
		}
	}
}

//==============================================================================
// sky list management
//==============================================================================

filelist_item_t *skylist;

static void SkyList_Clear (void)
{
	FileList_Clear (&skylist);
}

void SkyList_Rebuild (void)
{
	SkyList_Clear ();
	SkyList_Init ();
}

static void SkyList_AddFile (const char *path)
{
	static const char *const suffixes[] = {"up", "cube"}; // Sky_LoadSkyBox accepts six faces or a single cubemap image
	const char				 prefix[] = "gfx/env/";
	char					 skyname[MAX_QPATH];
	size_t					 len;
	int						 i;

	// pak files are passed in without any path filtering
	if (q_strncasecmp (path, prefix, sizeof (prefix) - 1) != 0)
		return;
	path += sizeof (prefix) - 1;

	if (!Image_IsSupportedExtension (COM_FileGetExtension (path)))
		return;

	COM_StripExtension (path, skyname, sizeof (skyname));
	len = strlen (skyname);
	for (i = 0; i < (int)countof (suffixes); i++)
	{
		size_t suffixlen = strlen (suffixes[i]);
		if (len > suffixlen && !q_strcasecmp (skyname + len - suffixlen, suffixes[i]))
		{
			skyname[len - suffixlen] = '\0';
			FileList_Add (skyname, &skylist);
			return;
		}
	}
}

static void SkyList_AddDirRec (const char *root, const char *relpath)
{
	findfile_t *find;
	char		child[MAX_OSPATH];
	char		fullpath[MAX_OSPATH];

	q_snprintf (fullpath, sizeof (fullpath), "%s/%s", root, relpath);
	for (find = Sys_FindFirst (fullpath, NULL); find; find = Sys_FindNext (find))
	{
		q_snprintf (child, sizeof (child), "%s/%s", relpath, find->name);
		if (find->attribs & FA_DIRECTORY)
		{
			if (find->name[0] == '.')
				continue;
			SkyList_AddDirRec (root, child);
			continue;
		}
		SkyList_AddFile (child);
	}
}

void SkyList_Init (void)
{
	searchpath_t *search;
	pack_t		 *pak;
	int			  i;

	for (search = com_searchpaths; search; search = search->next)
	{
		if (*search->filename) // directory
			SkyList_AddDirRec (search->filename, "gfx/env");
		else // pakfile
			for (i = 0, pak = search->pack; i < pak->numfiles; i++)
				SkyList_AddFile (pak->files[i].name);
	}
}

/*
==================
Host_Skies_f

list all potential skies
==================
*/
static void Host_Skies_f (void)
{
	int				 i;
	filelist_item_t *item;
	const char		*substr = Cmd_Argc () >= 2 ? Cmd_Argv (1) : NULL;
	char			 buf[256];

	for (item = skylist, i = 0; item; item = item->next)
	{
		if (substr && *substr)
		{
			if (!q_strcasestr (item->name, substr))
				continue;
			Con_SafePrintf ("   %s\n", COM_TintSubstring (item->name, substr, buf, sizeof (buf)));
		}
		else
			Con_SafePrintf ("   %s\n", item->name);
		i++;
	}

	if (substr && *substr)
	{
		if (i)
			Con_SafePrintf ("%i %s containing \"%s\"\n", i, i == 1 ? "sky" : "skies", substr);
		else
			Con_SafePrintf ("no skies found containing \"%s\"\n", substr);
	}
	else
	{
		if (i)
			Con_SafePrintf ("%i %s\n", i, i == 1 ? "sky" : "skies");
		else
			Con_SafePrintf ("no skies found\n");
	}
}

/*
==================
Host_Mods_f -- johnfitz

list all potential mod directories (contain either a pak file or a progs.dat)
==================
*/
static void Host_Mods_f (void)
{
	int				 i;
	filelist_item_t *mod;

	for (mod = modlist, i = 0; mod; mod = mod->next, i++)
		Con_SafePrintf ("   %s\n", mod->name);

	if (i)
		Con_SafePrintf ("%i mod(s)\n", i);
	else
		Con_SafePrintf ("no mods found\n");
}

//==============================================================================

/*
=============
Host_Mapname_f -- johnfitz
=============
*/
static void Host_Mapname_f (void)
{
	if (sv.active)
	{
		Con_Printf ("\"mapname\" is \"%s\"\n", sv.name);
		return;
	}

	if (cls.state == ca_connected)
	{
		Con_Printf ("\"mapname\" is \"%s\"\n", cl.mapname);
		return;
	}

	Con_Printf ("no map loaded\n");
}

/*
==================
Host_Status_f
==================
*/
static void Host_Status_f (void)
{
	void (*print_fn) (const char *fmt, ...) FUNCP_PRINTF (1, 2);

	client_t *client;
	int		  seconds;
	int		  minutes;
	int		  hours = 0;
	int		  j, i;

	qhostaddr_t addresses[32];
	int			numaddresses;

	if (cmd_source != src_client)
	{
		if (!sv.active)
		{
			Cmd_ForwardToServer ();
			return;
		}
		print_fn = Con_Printf;
	}
	else
		print_fn = SV_ClientPrintf;

	print_fn ("host:    %s\n", Cvar_VariableString ("hostname"));
	print_fn ("version: " ENGINE_NAME_AND_VER "\n");

	numaddresses = NET_ListAddresses (addresses, countof (addresses));
	for (i = 0; i < numaddresses; i++)
	{
		if (*addresses[i] == '[')
			print_fn ("ipv6:    %s\n", addresses[i]); // Spike -- FIXME: we should really have ports displayed here or something
		else
			print_fn ("tcp/ip:  %s\n", addresses[i]); // Spike -- FIXME: we should really have ports displayed here or something
	}
	if (ipv4Available)
		print_fn ("tcp/ip:  %s\n", my_ipv4_address); // Spike -- FIXME: we should really have ports displayed here or something
	if (ipv6Available)
		print_fn ("ipv6:    %s\n", my_ipv6_address);
	if (ipxAvailable)
		print_fn ("ipx:     %s\n", my_ipx_address);
	print_fn ("map:     %s\n", sv.name);
	print_fn ("players: %i active (%i max)\n\n", net_activeconnections, svs.maxclients);
	for (j = 0, client = svs.clients; j < svs.maxclients; j++, client++)
	{
		if (!client->active)
			continue;
		if (client->netconnection)
			seconds = (int)(net_time - NET_QSocketGetTime (client->netconnection));
		else
			seconds = 0;
		minutes = seconds / 60;
		if (minutes)
		{
			seconds -= (minutes * 60);
			hours = minutes / 60;
			if (hours)
				minutes -= (hours * 60);
		}
		else
			hours = 0;
		print_fn ("#%-2u %-16.16s  %3i  %2i:%02i:%02i\n", j + 1, client->name, (int)client->edict->v.frags, hours, minutes, seconds);
		if (cmd_source != src_client)
			print_fn ("   %s\n", client->netconnection ? NET_QSocketGetTrueAddressString (client->netconnection) : "botclient");
		else
			print_fn ("   %s\n", client->netconnection ? NET_QSocketGetMaskedAddressString (client->netconnection) : "botclient");
	}
}

/*
==================
Host_God_f

Sets client to godmode
==================
*/
static void Host_God_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	// johnfitz -- allow user to explicitly set god mode to on or off
	switch (Cmd_Argc ())
	{
	case 1:
		sv_player->v.flags = (int)sv_player->v.flags ^ FL_GODMODE;
		if (!((int)sv_player->v.flags & FL_GODMODE))
			SV_ClientPrintf ("godmode OFF\n");
		else
			SV_ClientPrintf ("godmode ON\n");
		break;
	case 2:
		if (atof (Cmd_Argv (1)))
		{
			sv_player->v.flags = (int)sv_player->v.flags | FL_GODMODE;
			SV_ClientPrintf ("godmode ON\n");
		}
		else
		{
			sv_player->v.flags = (int)sv_player->v.flags & ~FL_GODMODE;
			SV_ClientPrintf ("godmode OFF\n");
		}
		break;
	default:
		Con_Printf ("god [value] : toggle god mode. values: 0 = off, 1 = on\n");
		break;
	}
	// johnfitz
}

/*
==================
Host_Notarget_f
==================
*/
static void Host_Notarget_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	// johnfitz -- allow user to explicitly set notarget to on or off
	switch (Cmd_Argc ())
	{
	case 1:
		sv_player->v.flags = (int)sv_player->v.flags ^ FL_NOTARGET;
		if (!((int)sv_player->v.flags & FL_NOTARGET))
			SV_ClientPrintf ("notarget OFF\n");
		else
			SV_ClientPrintf ("notarget ON\n");
		break;
	case 2:
		if (atof (Cmd_Argv (1)))
		{
			sv_player->v.flags = (int)sv_player->v.flags | FL_NOTARGET;
			SV_ClientPrintf ("notarget ON\n");
		}
		else
		{
			sv_player->v.flags = (int)sv_player->v.flags & ~FL_NOTARGET;
			SV_ClientPrintf ("notarget OFF\n");
		}
		break;
	default:
		Con_Printf ("notarget [value] : toggle notarget mode. values: 0 = off, 1 = on\n");
		break;
	}
	// johnfitz
}

qboolean noclip_anglehack;

#define NOCLIP_UNSTICK_FINE_RADIUS	  8
#define NOCLIP_UNSTICK_SPHERE_RADIUS  512
#define NOCLIP_UNSTICK_SPHERE_STEP	  8
#define NOCLIP_UNSTICK_SPHERE_SAMPLES 192
#define NOCLIP_UNSTICK_LINE_STEPS	  16

static qboolean Host_Noclip_TestOrigin (edict_t *ent, const vec3_t origin)
{
	vec3_t	 saved;
	qboolean valid;

	VectorCopy (ent->v.origin, saved);
	VectorCopy (origin, ent->v.origin);
	valid = SV_TestEntityPosition (ent) == NULL;
	VectorCopy (saved, ent->v.origin);

	return valid;
}

static float Host_Noclip_DistanceSquared (const vec3_t a, const vec3_t b)
{
	vec3_t delta;

	VectorSubtract (a, b, delta);
	return DotProduct (delta, delta);
}

static qboolean Host_Noclip_SearchFibonacciSphere (edict_t *ent, const vec3_t base, int radius, vec3_t out)
{
	int			i;
	vec3_t		test;
	const float golden_angle = (float)(M_PI * (3.0 - sqrt (5.0)));
	const float inv_samples = 1.0f / NOCLIP_UNSTICK_SPHERE_SAMPLES;

	for (i = 0; i < NOCLIP_UNSTICK_SPHERE_SAMPLES; i++)
	{
		const float y = 1.0f - 2.0f * (i + 0.5f) * inv_samples;
		const float r = sqrt (1.0f - y * y);
		const float theta = golden_angle * i;
		const float x = cos (theta) * r;
		const float z = sin (theta) * r;

		test[0] = base[0] + x * radius;
		test[1] = base[1] + y * radius;
		test[2] = base[2] + z * radius;
		if (Host_Noclip_TestOrigin (ent, test))
		{
			VectorCopy (test, out);
			return true;
		}
	}

	return false;
}

static int Host_Noclip_NextSearchRadius (int radius)
{
	if (radius < NOCLIP_UNSTICK_FINE_RADIUS)
		return radius + 1;
	return radius + NOCLIP_UNSTICK_SPHERE_STEP;
}

static qboolean Host_Noclip_FindNearbyValidOrigin (edict_t *ent, vec3_t out)
{
	int	   radius;
	vec3_t base;

	VectorCopy (ent->v.origin, base);

	if (Host_Noclip_TestOrigin (ent, base))
	{
		VectorCopy (base, out);
		return true;
	}

	for (radius = 1; radius <= NOCLIP_UNSTICK_SPHERE_RADIUS; radius = Host_Noclip_NextSearchRadius (radius))
		if (Host_Noclip_SearchFibonacciSphere (ent, base, radius, out))
			return true;

	return false;
}

static qboolean Host_Noclip_FindValidOriginTowardOldOrigin (edict_t *ent, vec3_t out)
{
	int	   i;
	vec3_t current, low, high, mid;

	VectorCopy (ent->v.origin, current);
	if (!Host_Noclip_TestOrigin (ent, ent->v.oldorigin))
		return false;

	VectorCopy (ent->v.oldorigin, low);
	VectorCopy (current, high);
	for (i = 0; i < NOCLIP_UNSTICK_LINE_STEPS; i++)
	{
		mid[0] = (low[0] + high[0]) * 0.5f;
		mid[1] = (low[1] + high[1]) * 0.5f;
		mid[2] = (low[2] + high[2]) * 0.5f;

		if (Host_Noclip_TestOrigin (ent, mid))
			VectorCopy (mid, low);
		else
			VectorCopy (mid, high);
	}

	VectorCopy (low, out);
	return true;
}

static void Host_Noclip_Off (void)
{
	float	 best_dist, dist;
	qboolean found;
	vec3_t	 base, candidate, origin;

	noclip_anglehack = false;
	VectorCopy (sv_player->v.origin, base);

	best_dist = 0;
	found = false;
	if (Host_Noclip_FindNearbyValidOrigin (sv_player, candidate))
	{
		VectorCopy (candidate, origin);
		best_dist = Host_Noclip_DistanceSquared (base, candidate);
		found = true;
	}

	if (Host_Noclip_FindValidOriginTowardOldOrigin (sv_player, candidate))
	{
		dist = Host_Noclip_DistanceSquared (base, candidate);
		if (!found || dist < best_dist)
		{
			VectorCopy (candidate, origin);
			found = true;
		}
	}

	if (found)
	{
		VectorCopy (origin, sv_player->v.origin);
		VectorCopy (origin, sv_player->v.oldorigin);
		SV_VRContactPlayerRelocated (sv_player);
	}

	sv_player->v.movetype = MOVETYPE_WALK;
	if (found)
		SV_PrivatePlayerTeleported (sv_player, false);
	SV_ClientPrintf ("noclip OFF\n");
}

/*
==================
Host_Noclip_f
==================
*/
static void Host_Noclip_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	// johnfitz -- allow user to explicitly set noclip to on or off
	switch (Cmd_Argc ())
	{
	case 1:
		if (sv_player->v.movetype != MOVETYPE_NOCLIP)
		{
			noclip_anglehack = true;
			sv_player->v.movetype = MOVETYPE_NOCLIP;
			SV_ClientPrintf ("noclip ON\n");
		}
		else
		{
			Host_Noclip_Off ();
		}
		break;
	case 2:
		if (atof (Cmd_Argv (1)))
		{
			noclip_anglehack = true;
			sv_player->v.movetype = MOVETYPE_NOCLIP;
			SV_ClientPrintf ("noclip ON\n");
		}
		else
		{
			Host_Noclip_Off ();
		}
		break;
	default:
		Con_Printf ("noclip [value] : toggle noclip mode. values: 0 = off, 1 = on\n");
		break;
	}
	// johnfitz
}

/*
====================
Host_SetPos_f

adapted from fteqw, originally by Alex Shadowalker
====================
*/
static void Host_SetPos_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	if (Cmd_Argc () != 7 && Cmd_Argc () != 4)
	{
		SV_ClientPrintf ("usage:\n");
		SV_ClientPrintf ("   setpos <x> <y> <z>\n");
		SV_ClientPrintf ("   setpos <x> <y> <z> <pitch> <yaw> <roll>\n");
		SV_ClientPrintf ("current values:\n");
		SV_ClientPrintf (
			"   %i %i %i %i %i %i\n", (int)sv_player->v.origin[0], (int)sv_player->v.origin[1], (int)sv_player->v.origin[2], (int)sv_player->v.v_angle[0],
			(int)sv_player->v.v_angle[1], (int)sv_player->v.v_angle[2]);
		return;
	}

	if (sv_player->v.movetype != MOVETYPE_NOCLIP)
	{
		noclip_anglehack = true;
		sv_player->v.movetype = MOVETYPE_NOCLIP;
		SV_ClientPrintf ("noclip ON\n");
	}

	// make sure they're not going to whizz away from it
	sv_player->v.velocity[0] = 0;
	sv_player->v.velocity[1] = 0;
	sv_player->v.velocity[2] = 0;

	sv_player->v.origin[0] = atof (Cmd_Argv (1));
	sv_player->v.origin[1] = atof (Cmd_Argv (2));
	sv_player->v.origin[2] = atof (Cmd_Argv (3));
	SV_VRContactPlayerRelocated (sv_player);

	if (Cmd_Argc () == 7)
	{
		sv_player->v.angles[0] = atof (Cmd_Argv (4));
		sv_player->v.angles[1] = atof (Cmd_Argv (5));
		sv_player->v.angles[2] = atof (Cmd_Argv (6));
		sv_player->v.fixangle = 1;
	}

	SV_LinkEdict (sv_player, false);
	SV_PrivatePlayerTeleported (sv_player, false);
}

/*
==================
Host_Fly_f

Sets client to flymode
==================
*/
static void Host_Fly_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	// johnfitz -- allow user to explicitly set noclip to on or off
	switch (Cmd_Argc ())
	{
	case 1:
		if (sv_player->v.movetype != MOVETYPE_FLY)
		{
			sv_player->v.movetype = MOVETYPE_FLY;
			SV_ClientPrintf ("flymode ON\n");
		}
		else
		{
			sv_player->v.movetype = MOVETYPE_WALK;
			SV_ClientPrintf ("flymode OFF\n");
		}
		break;
	case 2:
		if (atof (Cmd_Argv (1)))
		{
			sv_player->v.movetype = MOVETYPE_FLY;
			SV_ClientPrintf ("flymode ON\n");
		}
		else
		{
			sv_player->v.movetype = MOVETYPE_WALK;
			SV_ClientPrintf ("flymode OFF\n");
		}
		break;
	default:
		Con_Printf ("fly [value] : toggle fly mode. values: 0 = off, 1 = on\n");
		break;
	}
	// johnfitz
}

/*
==================
Host_Ping_f

==================
*/
static void Host_Ping_f (void)
{
	int		  i, j;
	float	  total;
	client_t *client;

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	SV_ClientPrintf ("Client ping times:\n");
	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (!client->spawned || !client->netconnection)
			continue;
		total = 0;
		for (j = 0; j < NUM_PING_TIMES; j++)
			total += client->ping_times[j];
		total /= NUM_PING_TIMES;
		SV_ClientPrintf ("%4i %s\n", (int)(total * 1000), client->name);
	}
}

/*
===============================================================================

SERVER TRANSITIONS

===============================================================================
*/

/*
======================
Host_Map_f

handle a
map <servername>
command from the console.  Active clients are kicked off.
======================
*/
static void Host_Map_f (void)
{
	int	 i;
	char name[MAX_QPATH], *p;

	if (Cmd_Argc () < 2) // no map name given
	{
		if (cls.state == ca_dedicated)
		{
			if (sv.active)
				Con_Printf ("Current map: %s\n", sv.name);
			else
				Con_Printf ("Server not active\n");
		}
		else if (cls.state == ca_connected)
		{
			Con_Printf ("Current map: %s ( %s ) %s\n", cl.levelname, cl.mapname, cl.worldmodel ? va ("crc : %04x", cl.worldmodel->entities_crc) : "");
		}
		else
		{
			Con_Printf ("map <levelname>: start a new server\n");
		}
		return;
	}

	if (cmd_source != src_command)
		return;

	if (cls.state != ca_dedicated && CL_LeaveServerFiles (va ("%s %s", Cmd_Argv (0), Cmd_Args ())))
		return;

	cls.demonum = -1; // stop demo loop in case this fails

	/* Starting a local game abandons any reconnect a server ordered (save
	 * load, mod switch); its retries would otherwise end this game. */
	if (cls.state != ca_dedicated)
		CL_CancelAutoReconnect ();
	CL_Disconnect ();
	Host_ShutdownServer (false);

	if (cls.state != ca_dedicated)
	{
		IN_Activate ();
		key_dest = key_game; // remove console or menu
		m_state = m_none;
		SCR_BeginLoadingPlaque ();
	}

	svs.serverflags = 0; // haven't completed an episode yet
	svs.coop_loadgame_late_join_spawns_near = false;
	q_strlcpy (name, Cmd_Argv (1), sizeof (name));
	// remove (any) trailing ".bsp" from mapname -- S.A.
	p = strrchr (name, '.');
	if (p != NULL)
	{
		if (strcmp (p, ".bsp") == 0)
			*p = '\0';
	}
	PR_SwitchQCVM (&sv.qcvm);
	SV_SpawnServer (name);
	PR_SwitchQCVM (NULL);
	if (!sv.active)
	{
		SCR_EndLoadingPlaque ();
		return;
	}

	if (cls.state != ca_dedicated)
	{
		memset (cls.spawnparms, 0, MAX_MAPSTRING);
		for (i = 2; i < Cmd_Argc (); i++)
		{
			q_strlcat (cls.spawnparms, Cmd_Argv (i), MAX_MAPSTRING);
			q_strlcat (cls.spawnparms, " ", MAX_MAPSTRING);
		}

		Cmd_ExecuteString ("connect local", src_command);
	}
}

/*
======================
Host_Randmap_f

Loads a random map from the "maps" list.
======================
*/
static void Host_Randmap_f (void)
{
	int				 i, randlevel, numlevels;
	filelist_item_t *level;

	if (cmd_source != src_command)
		return;

	for (i = 0, numlevels = 0; ExtraMaps_NextLevel (&i);)
		numlevels++;

	if (numlevels == 0)
	{
		Con_Printf ("no maps\n");
		return;
	}

	randlevel = (COM_Rand () % numlevels);

	for (i = 0; (level = ExtraMaps_NextLevel (&i)) != NULL;)
	{
		if (--randlevel < 0)
		{
			Con_Printf ("Starting map %s...\n", level->name);
			Cbuf_AddText (va ("map %s\n", level->name));
			return;
		}
	}
}

/*
==================
Host_Changelevel_f

Goes to a new map, taking all clients along
==================
*/
static void Host_Changelevel_f (void)
{
	char level[MAX_QPATH];

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("changelevel <levelname> : continue game on a new level\n");
		return;
	}
	if (!sv.active || cls.demoplayback)
	{
		Con_Printf ("Only the server may changelevel\n");
		return;
	}
	Host_SavegameDrain ();

	if (autoload.value && sv.lastsave[0] && !q_strcasecmp (sv.name, Cmd_Argv (1)) && current_skill == (int)(skill.value + 0.5) && svs.maxclients == 1 &&
		!cl.intermission && svs.clients[0].active && (svs.clients[0].edict->v.health <= 0))
	{
		Cbuf_AddText ("\nrestart\n");
		return;
	}

	// johnfitz -- check for client having map before anything else
	q_snprintf (level, sizeof (level), "maps/%s.bsp", Cmd_Argv (1));
	if (!COM_FileExists (level, NULL))
		Host_Error ("cannot find map %s", level);
	// johnfitz

	if (cls.state != ca_dedicated)
		IN_Activate ();	 // -- S.A.
	key_dest = key_game; // remove console or menu
	m_state = m_none;
	PR_SwitchQCVM (&sv.qcvm);
	SV_SaveSpawnparms ();
	q_strlcpy (level, Cmd_Argv (1), sizeof (level));
	SV_SpawnServer (level);
	PR_SwitchQCVM (NULL);
	// also issue an error if spawn failed -- O.S.
	if (!sv.active)
		Host_Error ("cannot run map %s", level);
}

/*
==================
Host_Restart_f

Restarts the current server for a dead player
==================
*/
static void Host_Restart_f (void)
{
	char mapname[MAX_QPATH];

	if (cls.demoplayback || !sv.active)
		return;

	if (cmd_source != src_command)
		return;
	Host_SavegameDrain ();

	if (autoload.value && sv.lastsave[0] && q_strcasecmp (Cmd_Argv (1), "noload") && q_strcasecmp (Cmd_Argv (1), "force"))
	{
		Cbuf_AddText (va ("-use;-jump;-attack;%sload \"%s\"\n", autofastload.value > 0 ? "fast" : "", sv.lastsave));
		svs.changelevel_issued = false;
		return;
	}

	q_strlcpy (mapname, sv.name, sizeof (mapname)); // mapname gets cleared in spawnserver
	PR_SwitchQCVM (&sv.qcvm);
	SV_SpawnServer (mapname);
	PR_SwitchQCVM (NULL);
	if (!sv.active)
		Host_Error ("cannot restart map %s", mapname);
}

/*
==================
Host_Reconnect_f

This command causes the client to wait for the signon messages again.
This is sent just before a server changes levels
==================
*/
static void Host_Reconnect_f (void)
{
	if (cls.demoplayback) // cross-map demo playback fix from Baker
		return;

	if (key_dest == key_game)
		IN_Activate ();
	SCR_BeginLoadingPlaque ();
	cls.signon = 0; // need new connection messages
}

/*
=====================
Host_Connect_f

User command to connect to server
=====================
*/
static void Host_Connect_f (void)
{
	char name[MAX_OSPATH];
	unsigned int legacy_qsvr = 0;
	int host_arg = 1;

	if (Cmd_Argc () == 3 && !strcmp (Cmd_Argv (2), "qsvr1"))
	{
		legacy_qsvr = QSVR_PROTOCOL_PINNED;
	}
	else if (Cmd_Argc () > 2)
	{
		Con_Printf ("connect [server [qsvr1]]\n");
		return;
	}

	cls.demonum = -1; // stop demo loop in case this fails
	if (cls.demoplayback)
	{
		CL_StopPlayback ();
		CL_Disconnect ();
	}
	q_strlcpy (name, Cmd_Argv (host_arg), sizeof (name));
	SCR_BeginLoadingPlaque ();
	CL_EstablishConnection (name, legacy_qsvr);
	if (cls.state == ca_connected)
		Host_Reconnect_f ();
}

/*
===============================================================================

LOAD / SAVE GAME

===============================================================================
*/

#define SAVEGAME_VERSION	 5
#define SAVEGAME_VERSION_KEX 6
#define SAVEGAME_VERSION_MULTIPLAYER 7
#define COOP_AUTOSAVE_MAPSTART_DELAY 3.0
#define COOP_AUTOSAVE_RETRY_DELAY 5.0
#define COOP_AUTOSAVE_MAX_SLOTS 20

/*
===============
Host_SavegameComment

Writes a SAVEGAME_COMMENT_LENGTH character comment describing the current
===============
*/
static void Host_SavegameComment (char text[SAVEGAME_COMMENT_LENGTH + 1])
{
	int	 i;
	char kills[64];

	for (i = 0; i < SAVEGAME_COMMENT_LENGTH; i++)
		text[i] = ' ';
	text[SAVEGAME_COMMENT_LENGTH] = '\0';

	// Remove CR/LFs from level name to avoid broken saves, e.g. with autumn_sp map:
	// sanitize Level name:
	char cleanname[sizeof (cl.levelname)];
	COM_SanitizeDescriptionString (cleanname, sizeof (cleanname), cl.levelname[0] ? cl.levelname : cl.mapname, true);

	i = (int)strlen (cleanname);
	if (i > SAVEGAME_LEVEL_LENGTH)
		i = SAVEGAME_LEVEL_LENGTH;
	memcpy (text, cleanname, (size_t)i);

	q_snprintf (kills, sizeof (kills), "kills:%3i/%3i", cl.stats[STAT_MONSTERS], cl.stats[STAT_TOTALMONSTERS]);
	memcpy (text + SAVEGAME_LEVEL_LENGTH, kills, q_min (strlen (kills), SAVEGAME_COMMENT_LENGTH - SAVEGAME_LEVEL_LENGTH));

	// convert space to _ to make stdio happy
	for (i = 0; i < SAVEGAME_COMMENT_LENGTH; i++)
	{
		if (text[i] == ' ')
			text[i] = '_';
	}
}

typedef enum
{
	HOST_SAVE_MANUAL,
	HOST_SAVE_SP_AUTOSAVE,
	HOST_SAVE_COOP_AUTOSAVE
} host_savegame_purpose_t;

#define HOST_SAVEGAME_SLOT_COUNT 2

typedef enum
{
	HOST_SAVEGAME_SLOT_IDLE,
	HOST_SAVEGAME_SLOT_RESERVED,
	HOST_SAVEGAME_SLOT_RUNNING,
	HOST_SAVEGAME_SLOT_SUCCEEDED,
	HOST_SAVEGAME_SLOT_FAILED
} host_savegame_slot_state_t;

typedef struct
{
	byte   *data;
	size_t  length;
	size_t  capacity;
} host_savegame_buffer_t;

typedef struct
{
	SDL_Thread	 *thread;
	atomic_uint32_t state;
	byte		 *data;
	size_t		  length;
	host_savegame_buffer_t capture;
	edict_t *capture_edict;
	char		  name[MAX_OSPATH];
	char		  tempname[MAX_OSPATH];
	char		  savename[sizeof (sv.lastsave)];
	uint64_t	  request_sequence;
	host_savegame_purpose_t purpose;
	qboolean	  notify;
	double sp_save_time, sp_save_cheat;
	qboolean	  lastsave_eligible;
	qboolean	  autosave_mapstart;
	int		  autosave_slots;
	int		  autosave_next_slot;
	int		  autosave_secrets;
	int		  autosave_kill_bucket;
	int		  autosave_serverflags;
	double		  autosave_realtime;
	double		  autosave_retry_delay;
} host_savegame_slot_t;

static host_savegame_slot_t host_savegame_slots[HOST_SAVEGAME_SLOT_COUNT];
static uint64_t host_savegame_next_sequence;
static uint64_t host_savegame_lastsave_sequence;
static qboolean host_savegame_autosave_pending;

static qboolean Host_SavegameSinkAppend (void *context, const char *data,
	size_t length)
{
	host_savegame_buffer_t *buffer = (host_savegame_buffer_t *)context;
	size_t needed, capacity;
	byte *grown;

	if (!buffer || (!data && length) || length > SIZE_MAX - buffer->length)
		return false;
	if (!length)
		return true;
	needed = buffer->length + length;
	if (needed > buffer->capacity)
	{
		capacity = buffer->capacity ? buffer->capacity : 4096;
		while (capacity < needed)
		{
			if (capacity > SIZE_MAX / 2)
			{
				capacity = needed;
				break;
			}
			capacity *= 2;
		}
		grown = (byte *)Mem_Realloc (buffer->data, capacity);
		if (!grown)
			return false;
		buffer->data = grown;
		buffer->capacity = capacity;
	}
	memcpy (buffer->data + buffer->length, data, length);
	buffer->length = needed;
	return true;
}

static qboolean Host_SavegameSinkPrintf (savegame_sink_t *sink, const char *format, ...)
{
	char stack[512];
	char *buffer = stack;
	size_t capacity = sizeof (stack);
	int written;
	qboolean result;
	va_list args;

	for (;;)
	{
		va_start (args, format);
		written = vsnprintf (buffer, capacity, format, args);
		va_end (args);
		if (written >= 0 && (size_t)written < capacity)
			break;
		if (capacity > SIZE_MAX / 2)
		{
			if (buffer != stack)
				Mem_Free (buffer);
			return false;
		}
		if (written >= 0)
			capacity = (size_t)written + 1;
		else
			capacity *= 2;
		if (buffer != stack)
			Mem_Free (buffer);
		buffer = (char *)Mem_AllocNonZero (capacity);
		if (!buffer)
			return false;
	}
	result = sink && sink->write && sink->write (sink->context, buffer, (size_t)written);
	if (buffer != stack)
		Mem_Free (buffer);
	return result;
}

static qboolean Host_SavegameWriteClientName (savegame_sink_t *sink, const char *name)
{
	char encoded[(MAX_SCOREBOARDNAME - 1) * 2 + 2];
	int i, offset = 0;

	if (!name)
		name = "";
	for (i = 0; i < MAX_SCOREBOARDNAME - 1 && name[i]; i++)
		offset += q_snprintf (encoded + offset, sizeof (encoded) - (size_t)offset,
			"%02x", (unsigned char)name[i]);
	encoded[offset++] = '\n';
	return sink && sink->write && sink->write (sink->context, encoded, (size_t)offset);
}

static qboolean Host_SavegameReplaceFile (const char *tempname, const char *name)
{
#ifdef _WIN32
	wchar_t tempname_w[MAX_PATH];
	wchar_t name_w[MAX_PATH];

	if (!MultiByteToWideChar (CP_UTF8, 0, tempname, -1, tempname_w, (int)countof (tempname_w)) ||
		!MultiByteToWideChar (CP_UTF8, 0, name, -1, name_w, (int)countof (name_w)))
		return false;
	return MoveFileExW (tempname_w, name_w,
		MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
	return Sys_rename (tempname, name) == 0;
#endif
}

static void Host_SavegameReleaseSlot (host_savegame_slot_t *slot)
{
	if (slot->data)
		Mem_Free (slot->data);
	if (slot->capture.data)
		Mem_Free (slot->capture.data);
	if (slot->capture_edict)
		Mem_Free (slot->capture_edict);
	memset (slot, 0, sizeof (*slot));
	Atomic_StoreUInt32 (&slot->state, HOST_SAVEGAME_SLOT_IDLE);
}

static int Host_SavegameWriteThread (void *userdata)
{
	host_savegame_slot_t *slot = (host_savegame_slot_t *)userdata;
	FILE *file;
	qboolean succeeded;
	qboolean opened;

	file = Sys_fopen (slot->tempname, "w");
	opened = file != NULL;
	succeeded = file && fwrite (slot->data, 1, slot->length, file) == slot->length &&
		!ferror (file) && fflush (file) == 0;
	if (file)
	{
		if (fclose (file) != 0)
			succeeded = false;
	}
	if (succeeded)
		succeeded = Host_SavegameReplaceFile (slot->tempname, slot->name);
	/* A failed open did not create this path. Preserve an existing directory
	 * or inaccessible file instead of removing something the writer never owned. */
	if (!succeeded && opened)
		Sys_remove (slot->tempname);

	/* This release is the worker's final access to its slot. */
	Atomic_StoreUInt32 (&slot->state, succeeded ? HOST_SAVEGAME_SLOT_SUCCEEDED :
		HOST_SAVEGAME_SLOT_FAILED);
	return 0;
}

static void Host_SavegameCompleteSlot (host_savegame_slot_t *slot)
{
	host_savegame_slot_state_t state = (host_savegame_slot_state_t)
		Atomic_LoadUInt32 (&slot->state);

	if (state != HOST_SAVEGAME_SLOT_SUCCEEDED && state != HOST_SAVEGAME_SLOT_FAILED)
		return;
	if (slot->thread)
	{
		SDL_WaitThread (slot->thread, NULL);
		slot->thread = NULL;
	}
	if (state == HOST_SAVEGAME_SLOT_SUCCEEDED)
	{
		SaveList_Rebuild ();
		if (slot->purpose == HOST_SAVE_COOP_AUTOSAVE)
		{
			sv.coop_autosave_next_slot = (slot->autosave_next_slot + 1) % slot->autosave_slots;
			sv.coop_autosave_last_realtime = slot->autosave_realtime;
			sv.coop_autosave_last_secrets = slot->autosave_secrets;
			sv.coop_autosave_last_kill_bucket = slot->autosave_kill_bucket;
			sv.coop_autosave_last_serverflags = slot->autosave_serverflags;
			sv.coop_autosave_retry_realtime = 0;
			if (slot->autosave_mapstart)
				sv.coop_autosave_mapstart_done = true;
			Con_Printf ("Coop autosaved %s.sav.\n", slot->savename);
		}
		else
		{
			Con_Printf ("%sdone.\n", slot->notify ? "" : "[skipnotify]");
			if (slot->purpose == HOST_SAVE_SP_AUTOSAVE)
			{
				sv.autosave.time = slot->sp_save_time;
				sv.autosave.cheat = q_max (0.0, sv.autosave.cheat - slot->sp_save_cheat);
				sv.autosave.retry_realtime = 0;
			}
			if (slot->lastsave_eligible &&
				slot->request_sequence > host_savegame_lastsave_sequence)
			{
				q_strlcpy (sv.lastsave, slot->savename, sizeof (sv.lastsave));
				host_savegame_lastsave_sequence = slot->request_sequence;
			}
		}
	}
	else if (slot->purpose == HOST_SAVE_COOP_AUTOSAVE)
	{
		sv.coop_autosave_retry_realtime = realtime + slot->autosave_retry_delay;
		Con_DPrintf ("Coop autosave: couldn't finalize %s\n", slot->name);
	}
	else
	{
		if (slot->purpose == HOST_SAVE_SP_AUTOSAVE)
			sv.autosave.retry_realtime = realtime + 5.0;
		Con_Printf ("ERROR: couldn't finalize savegame.\n");
	}
	if (slot->purpose == HOST_SAVE_COOP_AUTOSAVE)
		host_savegame_autosave_pending = false;
	Host_SavegameReleaseSlot (slot);
}

void Host_SavegamePoll (void)
{
	int i;

	for (i = 0; i < HOST_SAVEGAME_SLOT_COUNT; i++)
	{
		host_savegame_slot_t *slot = &host_savegame_slots[i];
		host_savegame_slot_state_t state = (host_savegame_slot_state_t)
			Atomic_LoadUInt32 (&slot->state);
		if (state == HOST_SAVEGAME_SLOT_RESERVED && !slot->thread)
			Host_SavegameReleaseSlot (slot);
		else
			Host_SavegameCompleteSlot (slot);
	}
}

void Host_SavegameDrain (void)
{
	int i;

	for (i = 0; i < HOST_SAVEGAME_SLOT_COUNT; i++)
	{
		host_savegame_slot_t *slot = &host_savegame_slots[i];
		host_savegame_slot_state_t state = (host_savegame_slot_state_t)
			Atomic_LoadUInt32 (&slot->state);
		if (state == HOST_SAVEGAME_SLOT_RESERVED && !slot->thread)
		{
			Host_SavegameReleaseSlot (slot);
			continue;
		}
		if (state == HOST_SAVEGAME_SLOT_RUNNING)
		{
			assert (slot->thread);
			SDL_WaitThread (slot->thread, NULL);
			slot->thread = NULL;
		}
		Host_SavegameCompleteSlot (slot);
	}
}

static void Host_SavegameSetAutosaveMetadata (const char *savename, int slots,
	int next_slot, int secrets, int kill_bucket, int serverflags, double saved_realtime,
	double retry_delay, qboolean mapstart)
{
	int i;

	for (i = 0; i < HOST_SAVEGAME_SLOT_COUNT; i++)
	{
		host_savegame_slot_t *slot = &host_savegame_slots[i];
		if (slot->purpose != HOST_SAVE_COOP_AUTOSAVE || strcmp (slot->savename, savename) ||
			Atomic_LoadUInt32 (&slot->state) == HOST_SAVEGAME_SLOT_IDLE)
			continue;
		slot->autosave_slots = slots;
		slot->autosave_next_slot = next_slot;
		slot->autosave_secrets = secrets;
		slot->autosave_kill_bucket = kill_bucket;
		slot->autosave_serverflags = serverflags;
		slot->autosave_realtime = saved_realtime;
		slot->autosave_retry_delay = retry_delay;
		slot->autosave_mapstart = mapstart;
		host_savegame_autosave_pending = true;
		return;
	}
	Sys_Error ("Host_SavegameSetAutosaveMetadata: submitted save missing");
}

static qboolean Host_LoadgameHasPendingClients (void)
{
	int i;

	for (i = 0; i < svs.maxclients && i < MAX_SCOREBOARD; i++)
		if (sv.loadgame_client_saved[i])
			return true;
	return false;
}

static qboolean Host_LoadgameHasPendingSpawnParms (void)
{
	int i;

	for (i = 0; i < svs.maxclients; i++)
		if (svs.clients[i].active && svs.clients[i].spawn_parms_pending)
			return true;
	return false;
}

static int Host_LoadgameHexDigit (char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return 0;
}

static void Host_LoadgameDecodeClientName (const char *encoded, size_t encoded_length,
	char *name, size_t namesize)
{
	size_t i, bytes;

	if (!namesize)
		return;
	bytes = encoded_length / 2;
	if (bytes >= namesize)
		bytes = namesize - 1;
	for (i = 0; i < bytes; i++)
		name[i] = (char)((Host_LoadgameHexDigit (encoded[i * 2]) << 4) |
			Host_LoadgameHexDigit (encoded[i * 2 + 1]));
	name[bytes] = '\0';
}

static qboolean Host_LoadgameReadInheritedInt (const char *data, size_t length,
	size_t *offset, int *value)
{
	savegame_header_line_t line;

	return Savegame_PreflightReadLine (data, length, offset, &line) &&
		Savegame_PreflightInteger (line, value);
}

static qboolean Host_LoadgameReadInheritedFloat (const char *data, size_t length,
	size_t *offset, float *value)
{
	char token[SAVEGAME_PREFLIGHT_NUMBER_LINE_CAPACITY];
	char *end;
	float parsed;
	int saved_errno;
	savegame_header_line_t line;
	size_t i;

	if (!Savegame_PreflightReadLine (data, length, offset, &line) ||
		!line.length || line.length >= sizeof (token))
		return false;
	for (i = 0; i < line.length; i++)
		token[i] = line.data[i];
	token[line.length] = '\0';
	saved_errno = errno;
	errno = 0;
	parsed = strtof (token, &end);
	while (*end == ' ' || *end == '\t')
		end++;
	if (errno == ERANGE || end == token || *end || !isfinite (parsed))
	{
		errno = saved_errno;
		return false;
	}
	errno = saved_errno;
	*value = parsed;
	return true;
}

static qboolean Host_LoadgameParseIntegerToken (const char *token, int *value)
{
	char *end;
	long parsed;
	int saved_errno;

	saved_errno = errno;
	errno = 0;
	parsed = strtol (token, &end, 10);
	if (errno == ERANGE || end == token || *end || parsed < INT_MIN || parsed > INT_MAX)
	{
		errno = saved_errno;
		return false;
	}
	errno = saved_errno;
	*value = (int)parsed;
	return true;
}

static qboolean Host_LoadgameParseFloatToken (const char *token, float *value)
{
	char *end;
	float parsed;
	int saved_errno;

	saved_errno = errno;
	errno = 0;
	parsed = strtof (token, &end);
	if (errno == ERANGE || end == token || *end || !isfinite (parsed))
	{
		errno = saved_errno;
		return false;
	}
	errno = saved_errno;
	*value = parsed;
	return true;
}

static qboolean Host_LoadgameParseInheritedHeader (const char *start, size_t length,
	const char *after_version, int version, int *maxclients,
	qboolean saved_active[MAX_SCOREBOARD], qboolean saved_name_required[MAX_SCOREBOARD],
	char saved_names[MAX_SCOREBOARD][MAX_SCOREBOARDNAME], int saved_colors[MAX_SCOREBOARD],
	int saved_frags[MAX_SCOREBOARD], float saved_spawn_parms[MAX_SCOREBOARD][NUM_TOTAL_SPAWN_PARMS],
	float *skill_value, char *mapname, size_t mapname_size, float *time, const char **body)
{
	size_t offset = (size_t)(after_version - start);
	savegame_header_line_t line;
	int active, i, j;

	if (offset > length || !Savegame_PreflightReadLine (start, length, &offset, &line) ||
		!Host_LoadgameReadInheritedInt (start, length, &offset, maxclients) ||
		*maxclients < 1 || *maxclients > MAX_SCOREBOARD)
		return false;

	memset (saved_active, 0, MAX_SCOREBOARD * sizeof (saved_active[0]));
	memset (saved_name_required, 0, MAX_SCOREBOARD * sizeof (saved_name_required[0]));
	memset (saved_names, 0, MAX_SCOREBOARD * sizeof (saved_names[0]));
	memset (saved_colors, 0, MAX_SCOREBOARD * sizeof (saved_colors[0]));
	memset (saved_frags, 0, MAX_SCOREBOARD * sizeof (saved_frags[0]));
	memset (saved_spawn_parms, 0,
		MAX_SCOREBOARD * sizeof (saved_spawn_parms[0]));

	for (i = 0; i < *maxclients; i++)
	{
		if (!Host_LoadgameReadInheritedInt (start, length, &offset, &active) ||
			(active != 0 && active != 1))
			return false;
		saved_active[i] = active != 0;
		if (version == SAVEGAME_VERSION_MULTIPLAYER)
		{
			if (!Savegame_PreflightReadLine (start, length, &offset, &line) ||
				!Savegame_PreflightHexName (line))
				return false;
			Host_LoadgameDecodeClientName (line.data, line.length,
				saved_names[i], sizeof (saved_names[i]));
			saved_name_required[i] = *maxclients > 1 && saved_names[i][0] &&
				q_strcasecmp (saved_names[i], "unconnected");
		}
		if (!Host_LoadgameReadInheritedInt (start, length, &offset, &saved_colors[i]) ||
			!Host_LoadgameReadInheritedInt (start, length, &offset, &saved_frags[i]))
			return false;
		for (j = 0; j < NUM_BASIC_SPAWN_PARMS; j++)
			if (!Host_LoadgameReadInheritedFloat (start, length, &offset, &saved_spawn_parms[i][j]))
				return false;
	}

	if (!Host_LoadgameReadInheritedFloat (start, length, &offset, skill_value) ||
		!Savegame_PreflightReadLine (start, length, &offset, &line) ||
		!line.length || line.length >= mapname_size ||
		!Host_LoadgameReadInheritedFloat (start, length, &offset, time))
		return false;
	memcpy (mapname, line.data, line.length);
	mapname[line.length] = '\0';
	*body = start + offset;
	return true;
}

/*
===============
Host_SavegameWrite
===============
*/
#define HOST_SAVEGAME_ERROR(...) do { if (!quiet) Con_Printf (__VA_ARGS__); } while (0)
#define HOST_SAVEGAME_CAPTURE(...) do { if (!Host_SavegameSinkPrintf (&sink, __VA_ARGS__)) goto capture_failed; } while (0)

qboolean Host_IsSaving (void)
{
	for (int i = 0; i < HOST_SAVEGAME_SLOT_COUNT; ++i)
		if (Atomic_LoadUInt32 (&host_savegame_slots[i].state) != HOST_SAVEGAME_SLOT_IDLE)
			return true;
	return false;
}

static qboolean Host_SavegameWrite (const char *savename, host_savegame_purpose_t purpose, qboolean notify)
{
	char  name[MAX_OSPATH];
	char  tempname[MAX_OSPATH];
	int	  i, j, path_length;
	int	  frags;
	char  comment[SAVEGAME_COMMENT_LENGTH + 1];
	qboolean multiplayer_save, switched_qcvm;
	edict_t *client_snapshot = NULL;
	host_savegame_slot_t *slot = NULL;
	savegame_sink_t sink = {Host_SavegameSinkAppend, NULL};
	const qboolean quiet = purpose == HOST_SAVE_COOP_AUTOSAVE;
	const char *skipnotify = notify ? "" : "[skipnotify]";

	if (qcvm && qcvm != &sv.qcvm)
	{
		HOST_SAVEGAME_ERROR ("Can't save while another QuakeC VM is active.\n");
		return false;
	}

	if (!sv.active)
	{
		HOST_SAVEGAME_ERROR ("Not playing a local game.\n");
		return false;
	}
	if (sv.loadgame_multiplayer &&
		(Host_LoadgameHasPendingClients () || Host_LoadgameHasPendingSpawnParms ()))
	{
		HOST_SAVEGAME_ERROR ("Can't save while inherited multiplayer player states are pending.\n");
		return false;
	}

	if (sv.nomonsters)
	{
		HOST_SAVEGAME_ERROR ("Can't save when using \"nomonsters\".\n");
		return false;
	}

	if (cl.intermission)
	{
		HOST_SAVEGAME_ERROR ("Can't save in intermission.\n");
		return false;
	}

	multiplayer_save = svs.maxclients > 1;
	if (multiplayer_save)
	{
		if (!sv_save_multiplayer.value)
		{
			HOST_SAVEGAME_ERROR ("Can't save multiplayer games unless sv_save_multiplayer is 1.\n");
			return false;
		}
		if (!coop.value || deathmatch.value)
		{
			HOST_SAVEGAME_ERROR ("Multiplayer saves are only supported for coop games.\n");
			return false;
		}
		if (svs.maxclients > MAX_SCOREBOARD)
		{
			HOST_SAVEGAME_ERROR ("Can't save multiplayer games with more than %i players.\n", MAX_SCOREBOARD);
			return false;
		}
	}

	if (strstr (savename, ".."))
	{
		HOST_SAVEGAME_ERROR ("Relative pathnames are not allowed.\n");
		return false;
	}

	if (multiplayer_save)
	{
		qboolean active_client = false;
		for (i = 0; i < svs.maxclients; i++)
		{
			if (!svs.clients[i].active)
				continue;
			active_client = true;
			if (!svs.clients[i].spawned || !svs.clients[i].knowntoqc ||
				!svs.clients[i].edict || svs.clients[i].edict->free)
			{
				HOST_SAVEGAME_ERROR ("Can't savegame until every active player finishes signon.\n");
				return false;
			}
			for (j = NUM_BASIC_SPAWN_PARMS; j < NUM_TOTAL_SPAWN_PARMS; j++)
			{
				if (!isfinite (svs.clients[i].spawn_parms[j]))
				{
					HOST_SAVEGAME_ERROR ("Can't savegame with a non-finite extended spawn parm for player %i.\n", i + 1);
					return false;
				}
			}
		}
		if (!active_client)
		{
			HOST_SAVEGAME_ERROR ("Can't save a multiplayer game without active players.\n");
			return false;
		}
	}
	else
	{
		for (i = 0; i < svs.maxclients; i++)
		{
			if (svs.clients[i].active && svs.clients[i].edict &&
				svs.clients[i].edict->v.health <= 0)
			{
				HOST_SAVEGAME_ERROR ("Can't savegame with a dead player\n");
				return false;
			}
		}
	}

	path_length = q_snprintf (name, sizeof (name), "%s/%s", com_gamedir, savename);
	if (path_length < 0 || path_length >= (int)sizeof (name))
	{
		HOST_SAVEGAME_ERROR ("ERROR: savegame path is too long.\n");
		return false;
	}
	if ((size_t)path_length + sizeof (".sav") - 1 >= sizeof (name))
	{
		HOST_SAVEGAME_ERROR ("ERROR: savegame path is too long.\n");
		return false;
	}
	if (!q_strcasecmp (COM_FileGetExtension (name), "sav"))
	{
		name[strlen (name) - 4] = '\0';
		q_strlcat (name, ".sav", sizeof (name));
	}
	else
		COM_AddExtension (name, ".sav", sizeof (name));
	path_length = q_snprintf (tempname, sizeof (tempname), "%s.tmp", name);
	if (path_length < 0 || path_length >= (int)sizeof (tempname))
	{
		HOST_SAVEGAME_ERROR ("ERROR: savegame path is too long.\n");
		return false;
	}
	Host_SavegamePoll ();
	for (i = 0; i < HOST_SAVEGAME_SLOT_COUNT; i++)
	{
		host_savegame_slot_t *candidate = &host_savegame_slots[i];
		host_savegame_slot_state_t state = (host_savegame_slot_state_t)
			Atomic_LoadUInt32 (&candidate->state);
		if (state != HOST_SAVEGAME_SLOT_IDLE && !q_strcasecmp (candidate->name, name))
		{
			HOST_SAVEGAME_ERROR ("Savegame is already being written.\n");
			return false;
		}
		if (state == HOST_SAVEGAME_SLOT_IDLE && !slot)
			slot = candidate;
	}
	if (!slot)
	{
		HOST_SAVEGAME_ERROR ("Savegame writer is busy.\n");
		return false;
	}
	q_strlcpy (slot->name, name, sizeof (slot->name));
	q_strlcpy (slot->tempname, tempname, sizeof (slot->tempname));
	slot->lastsave_eligible = strlen (savename) < sizeof (sv.lastsave) - 1;
	q_strlcpy (slot->savename, savename, sizeof (slot->savename));
	if (slot->lastsave_eligible && !q_strcasecmp (COM_FileGetExtension (slot->savename), "sav"))
		slot->savename[strlen (slot->savename) - 4] = '\0';
	slot->purpose = purpose;
	slot->notify = notify;
	slot->sp_save_time = sv.qcvm.time;
	slot->sp_save_cheat = sv.autosave.cheat;
	slot->request_sequence = ++host_savegame_next_sequence;
	Atomic_StoreUInt32 (&slot->state, HOST_SAVEGAME_SLOT_RESERVED);
	/* Slot ownership begins before QC serialization, including Host_Error
	 * unwinding. A reserved, unsubmitted capture is released by lifecycle drain. */
	sink.context = &slot->capture;

	if (!quiet)
	{
		Con_SafePrintf ("%sSaving game to ", skipnotify);
		Con_LinkPrintf (name, "%s%s", skipnotify, savename);
		Con_SafePrintf ("%s...\n", skipnotify);
	}
	switched_qcvm = qcvm == NULL;
	if (switched_qcvm)
		PR_SwitchQCVM (&sv.qcvm);

	HOST_SAVEGAME_CAPTURE ("%i\n", multiplayer_save ? SAVEGAME_VERSION_MULTIPLAYER : SAVEGAME_VERSION);
	Host_SavegameComment (comment);
	HOST_SAVEGAME_CAPTURE ("%s\n", comment);
	/* Save the current parms. SetChangeParms is a level-transition callback. */
	if (multiplayer_save)
	{
		HOST_SAVEGAME_CAPTURE ("%i\n", svs.maxclients);
		for (i = 0; i < svs.maxclients; i++)
		{
			client_t *client = &svs.clients[i];
			frags = client->edict ? (int)client->edict->v.frags : 0;
			HOST_SAVEGAME_CAPTURE ("%i\n", client->active ? 1 : 0);
			if (!Host_SavegameWriteClientName (&sink, client->name))
				goto capture_failed;
			HOST_SAVEGAME_CAPTURE ("%i\n", client->colors);
			HOST_SAVEGAME_CAPTURE ("%i\n", frags);
			for (j = 0; j < NUM_BASIC_SPAWN_PARMS; j++)
				HOST_SAVEGAME_CAPTURE ("%f\n", client->spawn_parms[j]);
		}
	}
	else
	{
		for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
			HOST_SAVEGAME_CAPTURE ("%f\n", svs.clients->spawn_parms[i]);
	}
	HOST_SAVEGAME_CAPTURE ("%d\n", current_skill);
	HOST_SAVEGAME_CAPTURE ("%s\n", sv.name);
	HOST_SAVEGAME_CAPTURE ("%f\n", qcvm->time);

	// write the light styles
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
	{
		if (sv.lightstyles[i])
			HOST_SAVEGAME_CAPTURE ("%s\n", sv.lightstyles[i]);
		else
			HOST_SAVEGAME_CAPTURE ("m\n");
	}

	if (!ED_WriteGlobalsToSink (&sink))
		goto capture_failed;
	client_snapshot = multiplayer_save ? (edict_t *)Mem_Alloc (qcvm->edict_size) : NULL;
	slot->capture_edict = client_snapshot;
	if (multiplayer_save && !client_snapshot)
		goto capture_failed;
	for (i = 0; i < qcvm->num_edicts; i++)
	{
		if (multiplayer_save && i > 0 && i <= svs.maxclients)
		{
			if (!svs.clients[i - 1].active)
				HOST_SAVEGAME_CAPTURE ("{\n}\n");
			else
			{
				SV_CoopRespawnSaveClientEdict (EDICT_NUM (i), client_snapshot);
				if (!ED_WriteToSink (&sink, client_snapshot))
					goto capture_failed;
			}
		}
		else
			if (!ED_WriteToSink (&sink, EDICT_NUM (i)))
				goto capture_failed;
	}
	if (client_snapshot)
	{
		Mem_Free (client_snapshot);
		client_snapshot = NULL;
		slot->capture_edict = NULL;
	}

	// add extra info (lightstyles, precaches, etc) in a way that's supposed to be compatible with DP.
	// sidenote - this provides extended lightstyles and support for late precaches
	// it does NOT protect against spawnfunc precache changes - we would need to include makestatics here too (and optionally baselines, or just recalculate
	// those).
	HOST_SAVEGAME_CAPTURE ("/*\n");
	HOST_SAVEGAME_CAPTURE ("// QuakeSpasm extended savegame\n");
	for (i = MAX_LIGHTSTYLES; i < MAX_LIGHTSTYLES; i++)
	{
		if (sv.lightstyles[i])
			HOST_SAVEGAME_CAPTURE ("sv.lightstyles %i \"%s\"\n", i, sv.lightstyles[i]);
	}
	for (i = 1; i < MAX_MODELS; i++)
	{
		if (sv.model_precache[i])
			HOST_SAVEGAME_CAPTURE ("sv.model_precache %i \"%s\"\n", i, sv.model_precache[i]);
	}
	for (i = 1; i < MAX_SOUNDS; i++)
	{
		if (sv.sound_precache[i])
			HOST_SAVEGAME_CAPTURE ("sv.sound_precache %i \"%s\"\n", i, sv.sound_precache[i]);
	}
	for (i = 1; i < MAX_PARTICLETYPES; i++)
	{
		if (sv.particle_precache[i])
			HOST_SAVEGAME_CAPTURE ("sv.particle_precache %i \"%s\"\n", i, sv.particle_precache[i]);
	}

	HOST_SAVEGAME_CAPTURE ("sv.serverflags %i\n", svs.serverflags);
	if (multiplayer_save)
	{
		/* v7's fixed header stores only 16 parms per player. These private
		 * trailer records preserve donor-supported extended parms per client. */
		for (i = 0; i < svs.maxclients; i++)
		{
			if (!svs.clients[i].active)
				continue;
			for (j = NUM_BASIC_SPAWN_PARMS; j < NUM_TOTAL_SPAWN_PARMS; j++)
				HOST_SAVEGAME_CAPTURE ("client_spawnparm %i %i \"%f\"\n",
					i + 1, j + 1, svs.clients[i].spawn_parms[j]);
		}
	}
	else
	{
		for (i = NUM_BASIC_SPAWN_PARMS; i < NUM_TOTAL_SPAWN_PARMS; i++)
		{
			if (svs.clients->spawn_parms[i])
				HOST_SAVEGAME_CAPTURE ("spawnparm %i \"%f\"\n", i + 1, svs.clients->spawn_parms[i]);
		}
	}

	const char *fog_cmd = Fog_GetFogCommand (true);
	if (fog_cmd)
		HOST_SAVEGAME_CAPTURE ("%s", &fog_cmd[1]);

	const char *sky_cmd = Sky_GetSkyCommand (true);
	if (sky_cmd)
		HOST_SAVEGAME_CAPTURE ("%s", &sky_cmd[1]);

	HOST_SAVEGAME_CAPTURE ("*/\n");

	// Take the occasion to check the free-list
	// while the immutable capture still owns the current QC state.
	ED_CheckFreeList ();

	if (switched_qcvm)
		PR_SwitchQCVM (NULL);
	slot->data = slot->capture.data;
	slot->length = slot->capture.length;
	memset (&slot->capture, 0, sizeof (slot->capture));
	Atomic_StoreUInt32 (&slot->state, HOST_SAVEGAME_SLOT_RUNNING);
	slot->thread = SDL_CreateThread (Host_SavegameWriteThread, "Save writer", slot);
	if (!slot->thread)
	{
		Host_SavegameReleaseSlot (slot);
		HOST_SAVEGAME_ERROR ("ERROR: couldn't start savegame writer.\n");
		return false;
	}
	return true;

capture_failed:
	if (switched_qcvm)
		PR_SwitchQCVM (NULL);
	Host_SavegameReleaseSlot (slot);
	HOST_SAVEGAME_ERROR ("ERROR: couldn't capture savegame.\n");
	if (quiet)
		Con_DPrintf ("Coop autosave: couldn't capture %s\n", name);
	return false;
}

static void Host_CoopAutosaveFrame (void)
{
	int i;
	qboolean active_client = false;
	int found_secrets;
	int killed_monsters;
	int kill_interval;
	int kill_bucket;
	int serverflags;
	int slots;
	double kill_interval_value;
	double slots_value;
	float min_interval;
	const char *reason;
	char savename[MAX_QPATH];

	/* Keep inherited player restoration intact and leave all autosave state
	 * untouched until saved client snapshots and deferred parms are consumed. */
	if (sv.loadgame_multiplayer &&
		(Host_LoadgameHasPendingClients () || Host_LoadgameHasPendingSpawnParms ()))
		return;
	if (host_savegame_autosave_pending)
		return;

	kill_interval_value = (double)sv_coop_autosave_kill_interval.value;
	slots_value = (double)sv_coop_autosave_slots.value;
	min_interval = sv_coop_autosave_min_interval.value;
	if (!isfinite (realtime) || !isfinite (kill_interval_value) ||
		!isfinite (slots_value) || !isfinite (min_interval))
		return;
	if (qcvm == &sv.qcvm &&
		(!isfinite (qcvm->time) ||
		(pr_global_struct &&
		(!isfinite (pr_global_struct->found_secrets) ||
		(double)pr_global_struct->found_secrets < (double)INT_MIN ||
		(double)pr_global_struct->found_secrets > (double)INT_MAX ||
		!isfinite (pr_global_struct->killed_monsters) ||
		(double)pr_global_struct->killed_monsters < (double)INT_MIN ||
		(double)pr_global_struct->killed_monsters > (double)INT_MAX ||
		!isfinite (pr_global_struct->serverflags) ||
		(double)pr_global_struct->serverflags < (double)INT_MIN ||
		(double)pr_global_struct->serverflags > (double)INT_MAX))))
		return;

	if (!sv.active || sv.state != ss_active || sv.paused || svs.maxclients <= 1 ||
		!coop.value || deathmatch.value || !sv_save_multiplayer.value ||
		!SV_CoopFeatureEnabled (&sv_coop_autosave, true))
	{
		sv.coop_autosave_initialized = false;
		return;
	}

	if (!qcvm || qcvm != &sv.qcvm || !pr_global_struct)
		return;

	for (i = 0; i < svs.maxclients; i++)
	{
		if (!svs.clients[i].active)
			continue;
		active_client = true;
		if (!svs.clients[i].knowntoqc || !svs.clients[i].spawned ||
			!svs.clients[i].edict || svs.clients[i].edict->free)
			return;
	}
	if (!active_client)
		return;

	/* Dedicated servers do not receive the client-side intermission message. */
	{
		ddef_t *intermission = ED_FindGlobal ("intermission");
		dfunction_t *execute = ED_FindFunction ("execute_changelevel");
		if (intermission &&
			(intermission->type & ~DEF_SAVEGLOBAL) == ev_float &&
			execute && execute->numparms == 0 &&
			qcvm->globals[intermission->ofs] != 0)
			return;
	}

	found_secrets = (int)pr_global_struct->found_secrets;
	killed_monsters = (int)pr_global_struct->killed_monsters;
	if (kill_interval_value < 1.0)
		kill_interval_value = 1.0;
	else if (kill_interval_value > (double)INT_MAX)
		kill_interval_value = (double)INT_MAX;
	kill_interval = (int)kill_interval_value;
	kill_bucket = killed_monsters / kill_interval;
	serverflags = (int)pr_global_struct->serverflags;

	if (!sv.coop_autosave_initialized)
	{
		sv.coop_autosave_initialized = true;
		sv.coop_autosave_mapstart_done = false;
		sv.coop_autosave_last_realtime = 0;
		sv.coop_autosave_retry_realtime = 0;
		sv.coop_autosave_last_secrets = found_secrets;
		sv.coop_autosave_last_kill_bucket = kill_bucket;
		sv.coop_autosave_last_serverflags = serverflags;
	}

	reason = NULL;
	if (!sv.coop_autosave_mapstart_done && qcvm->time >= COOP_AUTOSAVE_MAPSTART_DELAY)
		reason = "map start";
	else if (found_secrets > sv.coop_autosave_last_secrets)
		reason = "secret";
	else if (kill_bucket > sv.coop_autosave_last_kill_bucket)
		reason = "monster progress";
	else if (serverflags != sv.coop_autosave_last_serverflags)
		reason = "serverflags";
	if (!reason)
		return;

	if (realtime < sv.coop_autosave_retry_realtime)
		return;

	if (min_interval < 0)
		min_interval = 0;
	if (sv.coop_autosave_last_realtime > 0 &&
		realtime - sv.coop_autosave_last_realtime < min_interval)
		return;

	if (slots_value < 1.0)
		slots_value = 1.0;
	else if (slots_value > (double)COOP_AUTOSAVE_MAX_SLOTS)
		slots_value = (double)COOP_AUTOSAVE_MAX_SLOTS;
	slots = (int)slots_value;
	q_snprintf (savename, sizeof (savename), "coop_auto%i",
		sv.coop_autosave_next_slot % slots);

	if (!Host_SavegameWrite (savename, HOST_SAVE_COOP_AUTOSAVE, false))
	{
		double retry_delay = min_interval > COOP_AUTOSAVE_RETRY_DELAY ?
			min_interval : COOP_AUTOSAVE_RETRY_DELAY;
		sv.coop_autosave_retry_realtime = realtime + retry_delay;
		return;
	}
	Host_SavegameSetAutosaveMetadata (savename, slots,
		sv.coop_autosave_next_slot % slots, found_secrets, kill_bucket, serverflags,
		realtime, min_interval > COOP_AUTOSAVE_RETRY_DELAY ? min_interval : COOP_AUTOSAVE_RETRY_DELAY,
		!strcmp (reason, "map start"));
}

static void Host_SingleplayerAutosaveFrame (void)
{
	float health_change, speed, elapsed, score;
	edict_t *autosave_player = svs.clients[0].edict;

	if (!autosave_player || autosave_player->free || !svs.clients[0].active || !svs.clients[0].spawned ||
		sv.paused || sv.nomonsters || deathmatch.value || realtime < sv.autosave.retry_realtime || sv_autosave.value <= 0.0f || sv_autosave_interval.value <= 0.f || svs.maxclients != 1 || autosave_player->v.health <= 0.f || cl.intermission )
		return;

	if (Host_IsSaving ())
	{
		sv.autosave.retry_realtime = realtime + 5.0;
		return;
	}

	if (cls.signon == SIGNONS)
	{
		// Track new secrets
		if (pr_global_struct->found_secrets != sv.autosave.prev_secrets)
		{
			sv.autosave.prev_secrets = pr_global_struct->found_secrets;
			sv.autosave.secret_boost = 1.f;
		}
		else
			sv.autosave.secret_boost = q_max (0.f, sv.autosave.secret_boost - host_frametime / 1.5f);
	}

	// Track health changes
	if (!sv.autosave.prev_health)
		sv.autosave.prev_health = autosave_player->v.health;
	health_change = autosave_player->v.health - sv.autosave.prev_health;
	if (health_change < 0.f)
		if (health_change < -3.f || autosave_player->v.health < 100.f || autosave_player->v.watertype == CONTENTS_SLIME || autosave_player->v.watertype == CONTENTS_LAVA)
			sv.autosave.hurt_time = qcvm->time;
	sv.autosave.prev_health = autosave_player->v.health;

	// Track attacking
	if (autosave_player->v.button0)
		sv.autosave.shoot_time = qcvm->time;

	// Time spent with cheats active doesn't count
	if (autosave_player->v.movetype == MOVETYPE_NOCLIP || (int)autosave_player->v.flags & (FL_GODMODE | FL_NOTARGET))
	{
		sv.autosave.cheat += host_frametime;
		return;
	}

	// Don't save if the player has been hurt recently
	if (qcvm->time - sv.autosave.hurt_time < 3.f)
		return;

	// Don't save if the player has fired recently
	if (qcvm->time - sv.autosave.shoot_time < 3.f)
		return;

	// Only save when the player slows down a bit
	speed = VectorLength (autosave_player->v.velocity);
	if (speed > 100.f)
		return;

	// Copper's func_void holds the player at the bottom for a bit before inflicting damage,
	// so we can't assume it's safe to save just because we're no longer falling
	if ((int)autosave_player->v.movetype == MOVETYPE_NONE)
		return;

	// Don't save too often
	elapsed = qcvm->time - sv.autosave.time - sv.autosave.cheat;
	if (elapsed < 3.f)
		return;

	// Compute a normalized autosave score

	// Base value is the fraction of the autosave interval already passed
	score = elapsed / sv_autosave_interval.value;
	// Scale down the score if health + armor is below 100 (save less often with lower health)
	score *= q_min (100.f, (autosave_player->v.health + autosave_player->v.armortype * autosave_player->v.armorvalue)) / 100.f;
	// Boost the score right after picking up health
	score += q_max (0.f, health_change) / 100.f;
	// Lower score a bit based on speed (favor standing still/slowing down)
	score -= (speed / 100.f) * 0.25f;
	// Boost the score after finding a secret
	score += sv.autosave.secret_boost * 0.25f;
	// Boost the score after teleporting
	score += CLAMP (0.f, 1.f - (qcvm->time - autosave_player->v.teleport_time) / 1.5f, 1.f) * 0.5f;

	// Only save if the score is high enough
	if (score < 1.f)
		return;

	if (!Host_SavegameWrite ("autosave", HOST_SAVE_SP_AUTOSAVE, false))
		sv.autosave.retry_realtime = realtime + 5.0;
}

void Host_AutosaveFrame (void)
{
	if (svs.maxclients == 1)
		Host_SingleplayerAutosaveFrame ();
	else
		Host_CoopAutosaveFrame ();
}

static void Host_Savegame_f (void)
{
	if (cmd_source != src_command)
		return;
	if (Cmd_Argc () < 2 || Cmd_Argc () > 3)
	{
		Con_Printf ("save <savename> : save a game\n");
		return;
	}
	Host_SavegameWrite (Cmd_Argv (1), HOST_SAVE_MANUAL, Cmd_Argc () < 3 || atof (Cmd_Argv (2)) != 0);
}

#undef HOST_SAVEGAME_ERROR
#undef HOST_SAVEGAME_CAPTURE

static void Send_Spawn_Info (client_t *c, qboolean loadgame)
{
	int		  i;
	client_t *client;
	edict_t	 *ent;

	// send all current names, colors, and frag counts
	SZ_Clear (&c->message);
	/* Fastload can discard unsent optional VR offers without a new
	 * serverinfo. Queue them again after this spawn completes. */
	c->weapon_contact_last_mode = -1;
	c->akimbo_last_advertised_mask = -1;

	// send time of update
	MSG_WriteByte (&c->message, svc_time);
	MSG_WriteFloat (&c->message, qcvm->time);
	if (c->protocol_qsvr != QSVR_PROTOCOL_PINNED &&
		(c->protocol_pext2 & PEXT2_PREDINFO))
		MSG_WriteShort (&c->message, (c->lastmovemessage & 0xffff));

	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (!client->knowntoqc)
			continue;

		MSG_WriteByte (&c->message, svc_updatename);
		MSG_WriteByte (&c->message, i);
		MSG_WriteString (&c->message, client->name);
		MSG_WriteByte (&c->message, svc_updatecolors);
		MSG_WriteByte (&c->message, i);
		MSG_WriteByte (&c->message, client->colors);

		MSG_WriteByte (&c->message, svc_updatefrags);
		MSG_WriteByte (&c->message, i);
		MSG_WriteShort (&c->message, client->old_frags);
	}

	// send all current light styles
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
	{
		MSG_WriteByte (&c->message, svc_lightstyle);
		MSG_WriteByte (&c->message, (char)i);
		MSG_WriteString (&c->message, sv.lightstyles[i]);
	}

	//
	// send some stats
	//
	MSG_WriteByte (&c->message, svc_updatestat);
	MSG_WriteByte (&c->message, STAT_TOTALSECRETS);
	MSG_WriteLong (&c->message, pr_global_struct->total_secrets);

	MSG_WriteByte (&c->message, svc_updatestat);
	MSG_WriteByte (&c->message, STAT_TOTALMONSTERS);
	MSG_WriteLong (&c->message, pr_global_struct->total_monsters);

	MSG_WriteByte (&c->message, svc_updatestat);
	MSG_WriteByte (&c->message, STAT_SECRETS);
	MSG_WriteLong (&c->message, pr_global_struct->found_secrets);

	MSG_WriteByte (&c->message, svc_updatestat);
	MSG_WriteByte (&c->message, STAT_MONSTERS);
	MSG_WriteLong (&c->message, pr_global_struct->killed_monsters);

	//
	// send a fixangle
	// Never send a roll angle, because savegames can catch the server
	// in a state where it is expecting the client to correct the angle
	// and it won't happen if the game was just loaded, so you wind up
	// with a permanent head tilt
	ent = EDICT_NUM (1 + (c - svs.clients));
	MSG_WriteByte (&c->message, svc_setangle);
	for (i = 0; i < 2; i++)
		if (loadgame)
			MSG_WriteAngle (&c->message, ent->v.v_angle[i], sv.protocolflags);
		else
			MSG_WriteAngle (&c->message, ent->v.angles[i], sv.protocolflags);
	MSG_WriteAngle (&c->message, 0, sv.protocolflags);

	if (!(c->protocol_pext2 & PEXT2_REPLACEMENTDELTAS))
		SV_WriteClientdataToMessage (c, &c->message);

	/* SZ_Clear above may discard early avatar updates or offers. Rebuild the
	 * table after signon data; the send path retries entries that do not fit. */
	SV_SendAvatarTable (c);
	if (!c->avatar_capable)
		c->avatar_offer_pending |= AVATAR_OFFER_NUMERIC;
	if (!c->avatar_custom_capable)
		c->avatar_offer_pending |= AVATAR_OFFER_CUSTOM;
}

static byte *Host_LoadgameClientEdictSnapshot (int clientnum)
{
	if (!sv.loadgame_client_edicts || clientnum < 0 || clientnum >= MAX_SCOREBOARD)
		return NULL;
	return sv.loadgame_client_edicts + (size_t)clientnum * sv.loadgame_client_edict_size;
}

static void Host_LoadgameSaveClientEdict (int clientnum, edict_t *ent)
{
	byte *snapshot = Host_LoadgameClientEdictSnapshot (clientnum);
	size_t payload_offset = offsetof (edict_t, v);

	if (!snapshot || !ent || ent->free || sv.loadgame_client_edict_size < payload_offset)
		return;
	memcpy (snapshot + payload_offset, &ent->v,
		sv.loadgame_client_edict_size - payload_offset);
	sv.loadgame_client_alpha[clientnum] = ent->alpha;
}

static edict_t *Host_LoadgameSavedClientEdict (int clientnum)
{
	return (edict_t *)Host_LoadgameClientEdictSnapshot (clientnum);
}

static void Host_LoadgameRestoreClientEdict (int clientnum, edict_t *ent)
{
	byte *snapshot = Host_LoadgameClientEdictSnapshot (clientnum);
	size_t payload_offset = offsetof (edict_t, v);

	if (!snapshot || !ent || sv.loadgame_client_edict_size < payload_offset)
		return;
	memcpy (&ent->v, snapshot + payload_offset,
		sv.loadgame_client_edict_size - payload_offset);
	ent->alpha = sv.loadgame_client_alpha[clientnum];
	ent->free = false;
}

/* Examine only native typed entity values. Discovery is read-only; relocation
 * matches one identity offset, including references in still-pending payloads. */
static int Host_LoadgameEntityReference (int *value, int from, int to, qboolean *referenced)
{
	int slot;
	if (*value < 0 || *value % qcvm->edict_size)
		return 0;
	slot = *value / qcvm->edict_size;
	if (slot >= qcvm->max_edicts)
		return 0;
	if (referenced)
	{
		if (slot > 0 && slot <= MAX_SCOREBOARD && sv.loadgame_client_saved[slot - 1])
			referenced[slot - 1] = true;
	}
	else if (*value == from)
		*value = to;
	return slot;
}

static int Host_LoadgameEntityReferences (int from, int to, qboolean *referenced)
{
	int i, j, highest = 0;
	for (i = 0; i < qcvm->num_edicts + MAX_SCOREBOARD; i++)
	{
		edict_t *ent;
		if (i < qcvm->num_edicts)
		{
			ent = EDICT_NUM (i);
			if (ent->free && !ent->retain_count)
				continue;
		}
		else
		{
			j = i - qcvm->num_edicts;
			if (!sv.loadgame_client_saved[j])
				continue;
			ent = Host_LoadgameSavedClientEdict (j);
		}
		for (j = 0; j < qcvm->numentityfields; j++)
			highest = q_max (highest, Host_LoadgameEntityReference (
				(int *)((byte *)&ent->v + qcvm->entityfieldofs[j]), from, to, referenced));
	}
	for (i = 0; i < qcvm->progs->numglobaldefs; i++)
	{
		ddef_t *def = &qcvm->globaldefs[i];
		if ((def->type & ~DEF_SAVEGLOBAL) == ev_entity)
			highest = q_max (highest, Host_LoadgameEntityReference (
				(int *)&qcvm->globals[def->ofs], from, to, referenced));
	}
	return highest;
}

static qboolean Host_LoadgameStageClientReferences (void)
{
	qboolean referenced[MAX_SCOREBOARD] = {false};
	int i, count = 0;
	int first = q_max (qcvm->num_edicts, Host_LoadgameEntityReferences (0, 0, referenced) + 1);
	for (i = 0; i < MAX_SCOREBOARD; i++)
		count += referenced[i] ? 1 : 0;
	if (!count)
		return true;
	/* Preflight the entire gap and all anchors before exposing or changing any
	 * edict/reference. Saved forward/free targets must never become anchors. */
	if (count > qcvm->max_edicts - first)
		return false;
	/* Parsing may have queued forward targets outside the final loaded body. */
	ED_RebuildFreeList (true);
	while (qcvm->num_edicts < first)
		ED_Free (ED_AllocFresh ());
	for (i = 0; i < MAX_SCOREBOARD; i++)
	{
		edict_t *anchor;
		if (!referenced[i])
			continue;
		anchor = ED_AllocFresh ();
		sv.loadgame_client_reference_anchors[i] = EDICT_TO_PROG (anchor);
		ED_Retain (anchor);
		ED_Free (anchor);
	}
	for (i = 0; i < MAX_SCOREBOARD; i++)
		if (referenced[i])
			Host_LoadgameEntityReferences ((i + 1) * qcvm->edict_size,
				sv.loadgame_client_reference_anchors[i], NULL);
	return true;
}

static void Host_LoadgameResolveClientReferences (int clientnum, edict_t *ent)
{
	int offset = sv.loadgame_client_reference_anchors[clientnum];
	if (!offset)
		return;
	Host_LoadgameEntityReferences (offset, ent ? EDICT_TO_PROG (ent) : 0, NULL);
	ED_Release (PROG_TO_EDICT (offset));
	sv.loadgame_client_reference_anchors[clientnum] = 0;
}

static void Host_LoadgameClearSavedClient (int clientnum)
{
	byte *snapshot = Host_LoadgameClientEdictSnapshot (clientnum);

	Host_LoadgameResolveClientReferences (clientnum, NULL);
	sv.loadgame_client_saved[clientnum] = false;
	sv.loadgame_client_name_required[clientnum] = false;
	sv.loadgame_client_names[clientnum][0] = '\0';
	memset (sv.loadgame_client_spawn_parms[clientnum], 0,
		sizeof (sv.loadgame_client_spawn_parms[clientnum]));
	sv.loadgame_client_colors[clientnum] = 0;
	sv.loadgame_client_old_frags[clientnum] = 0;
	sv.loadgame_client_alpha[clientnum] = ENTALPHA_DEFAULT;
	if (snapshot)
		memset (snapshot, 0, sv.loadgame_client_edict_size);
}

static void Host_LoadgameMaybeClearLoadedFlag (void)
{
	if (Host_LoadgameHasPendingClients ())
		return;
	sv.loadgame = false;
	sv.paused = false;
	memset (sv.loadgame_client_names, 0, sizeof (sv.loadgame_client_names));
	memset (sv.loadgame_client_name_required, 0, sizeof (sv.loadgame_client_name_required));
	memset (sv.loadgame_client_spawn_parms, 0, sizeof (sv.loadgame_client_spawn_parms));
	memset (sv.loadgame_client_colors, 0, sizeof (sv.loadgame_client_colors));
	memset (sv.loadgame_client_old_frags, 0, sizeof (sv.loadgame_client_old_frags));
}

static int Host_LoadgameFindSavedClientForSpawn (int clientnum, const char *client_name)
{
	int i;

	if (client_name && client_name[0] &&
		q_strcasecmp (client_name, "unconnected"))
	{
		if (clientnum >= 0 && clientnum < svs.maxclients && clientnum < MAX_SCOREBOARD &&
			sv.loadgame_client_saved[clientnum] && sv.loadgame_client_names[clientnum][0] &&
			!q_strcasecmp (sv.loadgame_client_names[clientnum], client_name))
			return clientnum;
		for (i = 0; i < svs.maxclients && i < MAX_SCOREBOARD; i++)
			if (sv.loadgame_client_saved[i] && sv.loadgame_client_names[i][0] &&
				!q_strcasecmp (sv.loadgame_client_names[i], client_name))
				return i;
	}

	if (clientnum >= 0 && clientnum < svs.maxclients && clientnum < MAX_SCOREBOARD &&
		sv.loadgame_client_saved[clientnum] && !sv.loadgame_client_name_required[clientnum])
		return clientnum;
	return -1;
}

static void Host_LoadgameGetSpawnParms (float spawn_parms[NUM_TOTAL_SPAWN_PARMS])
{
	int i;

	for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
		spawn_parms[i] = (&pr_global_struct->parm1)[i];
	for (; i < NUM_TOTAL_SPAWN_PARMS; i++)
	{
		ddef_t *g = ED_FindGlobal (va ("parm%i", i + 1));
		spawn_parms[i] = g ? qcvm->globals[g->ofs] : 0;
	}
}

/*
===============
Host_Loadgame_f
===============
*/
static void Host_Loadgame_f (void)
{
	static char *start;

	char		name[MAX_OSPATH];
	char		legacy_dir[MAX_OSPATH];
	char		savename[MAX_OSPATH];
	char		mapname[MAX_QPATH];
	float		time = 0.0f, tfloat = 0.0f;
	const char *data = NULL;
	int			i;
	edict_t	   *ent;
	int			entnum;
	int			version;
	int			saved_maxclients = 0;
	int			header_version;
	long		start_length;
	size_t		inherited_offset;
	savegame_dialect_t dialect;
	savegame_header_line_t inherited_line;
	savegame_preflight_metadata_t preflight;
	const char *inherited_body = NULL;
	float		spawn_parms[NUM_TOTAL_SPAWN_PARMS];
	qboolean	inherited_load = false;
	qboolean	saved_active[MAX_SCOREBOARD];
	qboolean	saved_name_required[MAX_SCOREBOARD];
	char		saved_names[MAX_SCOREBOARD][MAX_SCOREBOARDNAME];
	int		saved_colors[MAX_SCOREBOARD];
	int		saved_frags[MAX_SCOREBOARD];
	float		saved_spawn_parms[MAX_SCOREBOARD][NUM_TOTAL_SPAWN_PARMS];
	qboolean	saved_extended_spawnparm_seen[MAX_SCOREBOARD][NUM_TOTAL_SPAWN_PARMS - NUM_BASIC_SPAWN_PARMS];
	qboolean	was_recording = cls.demorecording;
	int			old_skill = current_skill;
	qboolean	fastload = !!strstr (Cmd_Argv (0), "fast") || autofastload.value;

	if (cmd_source != src_command)
		return;

	if (Cmd_Argc () != 2)
	{
		Con_Printf ("%s <savename> : load a game\n", Cmd_Argv (0));
		return;
	}
	if (cls.state != ca_dedicated && CL_LeaveServerFiles (va ("%s %s", Cmd_Argv (0), Cmd_Args ())))
		return;
	Host_SavegameDrain ();

	if (strstr (Cmd_Argv (1), ".."))
	{
		Con_Printf ("Relative pathnames are not allowed.\n");
		return;
	}

	q_strlcpy (savename, Cmd_Argv (1), sizeof (savename));

	// the file might still be being written
	Host_SavegameDrain ();

	if (nomonsters.value)
	{
		Con_Warning ("\"%s\" disabled automatically.\n", nomonsters.name);
		Cvar_SetValueQuick (&nomonsters, 0.f);
	}

	cls.demonum = -1; // stop demo loop in case this fails

	// avoid leaking if the previous Host_Loadgame_f failed with a Host_Error
	if (start != NULL)
	{
		Mem_Free (start);
		start = NULL;
	}

	q_snprintf (name, sizeof (name), "%s/%s", com_gamedir, savename);
	COM_AddExtension (name, ".sav", sizeof (name));
	start = (char *)COM_LoadMallocFile_TextMode_OSPath (name, &start_length);
	if (!start && COM_GetLegacySaveDir (legacy_dir, sizeof (legacy_dir)))
	{
		q_snprintf (name, sizeof (name), "%s/%s", legacy_dir, savename);
		COM_AddExtension (name, ".sav", sizeof (name));
		start = (char *)COM_LoadMallocFile_TextMode_OSPath (name, &start_length);
	}
	if (!start)
	{
		SCR_EndLoadingPlaque ();
		Con_Printf ("ERROR: couldn't open.\n");
		return;
	}

	version = -1;
	dialect = start_length < 0 ? SAVEGAME_DIALECT_MALFORMED : Savegame_ClassifyHeader (start, (size_t)start_length, &version);
	if (dialect == SAVEGAME_DIALECT_INHERITED6 || dialect == SAVEGAME_DIALECT_INHERITED7)
	{
		inherited_load = true;
		if (start_length < 0 || !Savegame_ValidateInheritedHeader (start, (size_t)start_length,
			MAX_SCOREBOARD, &preflight))
		{
			Mem_Free (start);
			start = NULL;
			SCR_EndLoadingPlaque ();
			Con_Printf ("ERROR: inherited multiplayer save header is malformed or truncated.\n");
			return;
		}
		if (preflight.saved_maxclients != svs.maxclients)
		{
			Mem_Free (start);
			start = NULL;
			SCR_EndLoadingPlaque ();
			Con_Printf ("ERROR: savegame was made with maxplayers %i; current maxplayers is %i. Set maxplayers %i before loading.\n",
				preflight.saved_maxclients, svs.maxclients, preflight.saved_maxclients);
			return;
		}
		inherited_offset = 0;
		if (!Savegame_PreflightReadLine (start, (size_t)start_length, &inherited_offset, &inherited_line) ||
			!Savegame_PreflightInteger (inherited_line, &header_version) || header_version != version ||
			!Host_LoadgameParseInheritedHeader (start, (size_t)start_length, start + inherited_offset,
				version, &saved_maxclients, saved_active, saved_name_required, saved_names,
				saved_colors, saved_frags, saved_spawn_parms, &tfloat, mapname, sizeof (mapname),
				&time, &inherited_body) || saved_maxclients != preflight.saved_maxclients)
		{
			Mem_Free (start);
			start = NULL;
			SCR_EndLoadingPlaque ();
			Con_Printf ("ERROR: inherited multiplayer save header is malformed or truncated.\n");
			return;
		}
	}
	else if (dialect != SAVEGAME_DIALECT_LEGACY5 && dialect != SAVEGAME_DIALECT_KEX6)
	{
		Mem_Free (start);
		start = NULL;
		SCR_EndLoadingPlaque ();
		if (dialect == SAVEGAME_DIALECT_AMBIGUOUS)
			Con_Printf ("ERROR: ambiguous version 6 savegame header.\n");
		else
			Con_Printf ("ERROR: unsupported or malformed savegame header (version %d).\n", version);
		return;
	}

	Con_Printf ("Loading game from %s...\n", name);

	if (nomonsters.value)
	{
		Con_Warning ("\"%s\" disabled automatically.\n", nomonsters.name);
		Cvar_SetValueQuick (&nomonsters, 0.f);
	}

	cls.demonum = -1; // stop demo loop in case this fails

	if (!inherited_load)
		data = COM_ParseIntNewline (start, &version);
	if (dialect == SAVEGAME_DIALECT_KEX6)
	{
		char game[MAX_QPATH], paths[1024];
		data = COM_ParseStringNewline (data);
		if (COM_ModForbiddenChars (com_token) || strlen (com_token) >= sizeof (game))
		{
			Mem_Free (start);
			start = NULL;
			Host_Error ("Invalid game directory in KEX save");
			return;
		}
		q_strlcpy (game, com_token, sizeof (game));
		q_snprintf (paths, sizeof (paths), "%s%s%s", GAMENAME, q_strcasecmp (game, GAMENAME) ? ";" : "", q_strcasecmp (game, GAMENAME) ? game : "");
		if (q_strcasecmp (paths, COM_GetGameNames (true)))
		{
			filelist_item_t *mod;
			for (mod = modlist; mod; mod = mod->next)
				if (!q_strcasecmp (mod->name, game))
					break;
			if ((!mod && q_strcasecmp (game, GAMENAME)) || !registered.value)
			{
				Con_Printf ("ERROR: cannot switch to mod \"%s\" for this save.\n", game);
				Mem_Free (start);
				start = NULL;
				SCR_EndLoadingPlaque ();
				return;
			}
			// Configuration scripts may load another save. Do not retain a parser
			// pointer into the shared save buffer while executing them.
			Mem_Free (start);
			start = NULL;
			COM_SwitchGame (paths);
			Cbuf_Execute ();
			if (key_dest == key_menu)
				M_ToggleMenu_f ();
			fastload = false;
			was_recording = false;

			Mem_Free (start);
			start = NULL;
			start = (char *)COM_LoadMallocFile_TextMode_OSPath (name, &start_length);
			if (!start)
			{
				SCR_EndLoadingPlaque ();
				Con_Printf ("ERROR: couldn't reopen %s.\n", name);
				return;
			}
			dialect = start_length < 0 ? SAVEGAME_DIALECT_MALFORMED : Savegame_ClassifyHeader (start, (size_t)start_length, &version);
			data = COM_ParseIntNewline (start, &version);
			data = COM_ParseStringNewline (data);
			if (dialect != SAVEGAME_DIALECT_KEX6 || version != SAVEGAME_VERSION_KEX || strcmp (com_token, game))
			{
				Mem_Free (start);
				start = NULL;
				Host_Error ("Savegame changed while switching games");
				return;
			}
		}
	}
	else if (!inherited_load && (dialect != SAVEGAME_DIALECT_LEGACY5 || version != SAVEGAME_VERSION))
	{
		Mem_Free (start);
		start = NULL;
		Host_Error ("Savegame is version %i, not %i or %i", version, SAVEGAME_VERSION, SAVEGAME_VERSION_KEX);
		return;
	}
	if (inherited_load)
	{
		data = inherited_body;
		memset (spawn_parms, 0, sizeof (spawn_parms));
		memset (saved_extended_spawnparm_seen, 0, sizeof (saved_extended_spawnparm_seen));
	}
	else
	{
		data = COM_ParseStringNewline (data);
		for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
			data = COM_ParseFloatNewline (data, &spawn_parms[i]);
		for (; i < NUM_TOTAL_SPAWN_PARMS; i++)
			spawn_parms[i] = 0;
	}
	// this silliness is so we can load 1.06 save files, which have float skill values
	if (!inherited_load)
	{
		const char *next = COM_ParseFloatNewline (data, &tfloat);
		if (next == data)
		{
			Mem_Free (start);
			start = NULL;
			Con_Printf ("ERROR: invalid skill in savegame header.\n");
			return;
		}
		data = next;
	}
	/* A failed conversion must not become a default skill or an undefined cast. */
	if (!isfinite (tfloat) || tfloat + 0.1 < (double)INT_MIN ||
		tfloat + 0.1 > (double)INT_MAX)
	{
		Mem_Free (start);
		start = NULL;
		Con_Printf ("ERROR: invalid skill in savegame header.\n");
		return;
	}
	current_skill = (int)(tfloat + 0.1);
	Cvar_SetValue ("skill", (float)current_skill);

	if (!inherited_load)
	{
		data = COM_ParseStringNewline (data);
		q_strlcpy (mapname, com_token, sizeof (mapname));
		const char *next = COM_ParseFloatNewline (data, &time);
		if (next == data)
		{
			Mem_Free (start);
			start = NULL;
			Con_Printf ("ERROR: invalid time in savegame header.\n");
			return;
		}
		data = next;
	}
	if (!isfinite (time))
	{
		Mem_Free (start);
		start = NULL;
		Con_Printf ("ERROR: invalid time in savegame header.\n");
		return;
	}
	if (inherited_load)
		fastload = false;
	/* Private command history belongs to the connection, not the restored QC
	 * world. Reconnect through the existing load path to discard old input. */
	if (fastload && sv.active && svs.maxclients == 1 &&
		svs.clients[0].protocol_qsvr == QSVR_PROTOCOL_PINNED)
		fastload = false;

	if (fastload && (!sv.active || cls.signon != SIGNONS || svs.maxclients != 1))
	{
		Con_Printf ("Can't fastload (first load, or is a client multiplayer game)\n");
		fastload = 0;
	}
	if (fastload && (strcmp (mapname, sv.name) || current_skill != old_skill))
	{
		Con_Printf ("Can't fastload (%s skill %d vs %s skill %d)\n", mapname, current_skill, sv.name, old_skill);
		fastload = 0;
	}
	if (fastload && cl.intermission)
	{
		// we could if we reset cl.intermission and the music, but some mods still struggle
		Con_Printf ("Can't fastload during an intermission\n");
		fastload = 0;
	}

	if (!fastload)
	{
		/* Loading restarts the server and drops everyone. Tell connected
		 * clients to come back to this server (they get their saved slots);
		 * clients without this support are dropped as before. */
		if (cls.state == ca_dedicated && sv.active)
		{
			int slot, remote = 0;
			for (slot = 0; slot < svs.maxclients; slot++)
				remote += svs.clients[slot].active;
			if (remote)
			{
				byte notice[512];
				sizebuf_t msg = {0};
				client_t *saved_host_client = host_client;
				msg.data = notice;
				msg.maxsize = sizeof (notice);
				MSG_WriteByte (&msg, svc_stufftext);
				MSG_WriteString (&msg, va ("qs_reconnect_game \"%s\" \"-\" 3 2 120\n", COM_SkipPath (com_gamedir)));
				if (NET_SendToAll (&msg, 5.0))
					Con_Printf ("load: some clients could not be told to reconnect\n");
				host_client = saved_host_client;
			}
		}
		SCR_BeginLoadingPlaque ();
		CL_Disconnect_f ();
	}
	else if (cls.demorecording) // demo playback can't deal with backward timestamps, so record a map change
		CL_Stop_f ();

	PR_SwitchQCVM (&sv.qcvm);

	if (!fastload)
		SV_SpawnServer (mapname);

	if (!sv.active)
	{
		PR_SwitchQCVM (NULL);
		Mem_Free (start);
		start = NULL;
		SCR_EndLoadingPlaque ();
		Con_Printf ("Couldn't load map\n");
		return;
	}
	if (!fastload)
	{
		sv.paused = true; // pause until all clients connect
		sv.loadgame = true;
		sv.loadgame_multiplayer = inherited_load;
		svs.coop_loadgame_late_join_spawns_near =
			(svs.maxclients > 1 && coop.value && !deathmatch.value);
	}
	else
		S_StopAllSounds (true, true); // do this before parsing the edicts, since that may take a while

	if (was_recording)
		CL_Resume_Record (fastload);

	// load the light styles
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
	{
		data = COM_ParseStringNewline (data);
		sv.lightstyles[i] = (const char *)q_strdup (com_token);
	}

	if (fastload) // can be done for normal loads too, but keep the previous behavior
		PR_ClearEdictStrings ();

	// load the edicts out of the savegame file
	entnum = -1; // -1 is the globals
	while (*data)
	{
		while (*data == ' ' || *data == '\r' || *data == '\n')
			data++;
		if (data[0] == '/' && data[1] == '*' && (data[2] == '\r' || data[2] == '\n'))
		{ // looks like an extended saved game
			char	   *end;
			const char *ext;
			ext = data + 2;
			while ((end = (char *)strchr (ext, '\n')))
			{
				*end = 0;
				ext = COM_Parse (ext);
				if (!strcmp (com_token, "sv.lightstyles"))
				{
					int idx;
					ext = COM_Parse (ext);
					idx = atoi (com_token);
					ext = COM_Parse (ext);
					if (idx >= 0 && idx < MAX_LIGHTSTYLES)
					{
						if (*com_token)
							sv.lightstyles[idx] = (const char *)q_strdup (com_token);
						else
							sv.lightstyles[idx] = NULL;
					}
				}
				else if (!strcmp (com_token, "sv.model_precache"))
				{
					int idx;
					ext = COM_Parse (ext);
					idx = atoi (com_token);
					ext = COM_Parse (ext);
					if (idx >= 1 && idx < MAX_MODELS)
					{
						sv.model_precache[idx] = (const char *)q_strdup (com_token);
						sv.models[idx] = Mod_ForName (sv.model_precache[idx], idx == 1);
						// if (idx == 1)
						//	sv.worldmodel = sv.models[idx];
					}
				}
				else if (!strcmp (com_token, "sv.sound_precache"))
				{
					int idx;
					ext = COM_Parse (ext);
					idx = atoi (com_token);
					ext = COM_Parse (ext);
					if (idx >= 1 && idx < MAX_SOUNDS)
						sv.sound_precache[idx] = (const char *)q_strdup (com_token);
				}
				else if (!strcmp (com_token, "sv.particle_precache"))
				{
					int idx;
					ext = COM_Parse (ext);
					idx = atoi (com_token);
					ext = COM_Parse (ext);
					if (idx >= 1 && idx < MAX_PARTICLETYPES)
					{
						Mem_Free (sv.particle_precache[idx]);
						sv.particle_precache[idx] = (const char *)q_strdup (com_token);
					}
				}
				else if (!strcmp (com_token, "sv.serverflags") || !strcmp (com_token, "svs.serverflags"))
				{
					int fl;
					ext = COM_Parse (ext);
					fl = atoi (com_token);
					svs.serverflags = fl;
				}
				else if (!inherited_load && !strcmp (com_token, "spawnparm"))
				{
					int idx;
					ext = COM_Parse (ext);
					idx = atoi (com_token);
					ext = COM_Parse (ext);
					if (idx >= 1 && idx <= NUM_TOTAL_SPAWN_PARMS)
						spawn_parms[idx - 1] = atof (com_token);
				}
				else if (dialect == SAVEGAME_DIALECT_INHERITED7 &&
					!strcmp (com_token, "client_spawnparm"))
				{
					int slot, parm = 0;
					float value = 0.0f;
					qboolean valid = true;

					ext = COM_Parse (ext);
					valid = Host_LoadgameParseIntegerToken (com_token, &slot);
					ext = COM_Parse (ext);
					valid = valid && Host_LoadgameParseIntegerToken (com_token, &parm);
					ext = COM_Parse (ext);
					valid = valid && Host_LoadgameParseFloatToken (com_token, &value);
					ext = COM_Parse (ext);
					valid = valid && !com_token[0] && slot >= 1 && slot <= saved_maxclients &&
						parm > NUM_BASIC_SPAWN_PARMS && parm <= NUM_TOTAL_SPAWN_PARMS &&
						saved_active[slot - 1];
					if (valid && saved_extended_spawnparm_seen[slot - 1][parm - NUM_BASIC_SPAWN_PARMS - 1])
						valid = false;
					if (!valid)
					{
						Mem_Free (start);
						start = NULL;
						Host_Error ("Invalid inherited client_spawnparm trailer record");
						return;
					}
					saved_spawn_parms[slot - 1][parm - 1] = value;
					saved_extended_spawnparm_seen[slot - 1][parm - NUM_BASIC_SPAWN_PARMS - 1] = true;
				}
				else if (!strcmp (com_token, "fog") && fastload)
				{
					float d, r, g, b;
					ext = COM_Parse (ext);
					d = atof (com_token);
					ext = COM_Parse (ext);
					r = atof (com_token);
					ext = COM_Parse (ext);
					g = atof (com_token);
					ext = COM_Parse (ext);
					b = atof (com_token);
					Fog_Update (d, r, g, b, 0.0f);
				}
				else if (!strcmp (com_token, "sky") && fastload)
				{
					ext = COM_Parse (ext);
					Sky_LoadSkyBox (com_token);
				}
				else if (!strcmp (com_token, "skyfog") && fastload)
				{
					ext = COM_Parse (ext);
					Sky_SetSkyfog (atof (com_token));
				}
				*end = '\n';
				ext = end + 1;
			}
		}

		data = COM_Parse (data);
		if (!com_token[0])
			break; // end of file
		if (strcmp (com_token, "{"))
		{
			Host_Error ("First token isn't a brace");
		}

		if (entnum == -1)
		{ // parse the global vars
			data = ED_ParseSavedGlobals (data);
		}
		else
		{ // parse an edict
			ent = EDICT_NUM (entnum);
			if (entnum < qcvm->num_edicts)
			{
				if (ent->free)
					ED_RemoveFromFreeList (ent);
				ent->free = false;
				memset (&ent->v, 0, qcvm->progs->entityfields * 4);
			}
			else
			{
				// adjust qcvm->num_edicts for consistency:
				qcvm->num_edicts = q_max (qcvm->num_edicts, entnum + 1);
				memset (ent, 0, qcvm->edict_size);

				assert (!ent->free);

				ent->baseline = nullentitystate;
#if defined(DEBUG) || defined(_DEBUG)
				// fill debug fields, they were overwriten above:
				ent->qcvm_owner = qcvm;
				ent->edict_ptr = ent;
				ent->edict_num = entnum;
#endif
			}
			data = ED_ParseSavedEdict (data, ent);

			// link it into the bsp tree
			if (!ent->free)
				SV_LinkEdict (ent, false);
		}

		entnum++;
	}

	if (inherited_load && entnum < qcvm->reserved_edicts)
	{
		/* Every reserved player slot must have a serialized block before it can
		 * be queued for reconnect; otherwise SV_ConnectClient could index past
		 * the parsed edict range. */
		for (i = 1; i <= svs.maxclients; i++)
		{
			ent = EDICT_NUM_NO_CHECK (i);
			if (!ent->free)
				ED_Free (ent);
		}
		sv.loadgame = false;
		sv.loadgame_multiplayer = false;
		sv.paused = false;
		Mem_Free (start);
		start = NULL;
		Host_Error ("Inherited save is missing the world or reserved player edict blocks");
		return;
	}

	qcvm->time = time;
	memset (&sv.autosave, 0, sizeof (sv.autosave)); // fastload keeps sv, so drop times from after this point
	sv.autosave.time = time;

	// we finished the edicts loading, free the excess > entnum
	for (i = entnum; i < qcvm->num_edicts; i++)
	{
		ED_Free (EDICT_NUM (i));
	}
	// adjust to the effective nb of edicts
	qcvm->num_edicts = entnum;

	if (inherited_load)
	{
		int invalid_slot = -1;

		/* The header's active flag promises a saved player. Reject a matching
		 * block that parsed empty instead of silently discarding that state. */
		for (i = 0; i < saved_maxclients; i++)
		{
			ent = EDICT_NUM_NO_CHECK (i + 1);
			if (saved_active[i] && (ent->free || !ent->v.netname ||
				!PR_GetString (ent->v.netname)[0]))
			{
				invalid_slot = i;
				break;
			}
		}
		if (invalid_slot >= 0)
		{
			for (i = 1; i <= svs.maxclients; i++)
			{
				ent = EDICT_NUM_NO_CHECK (i);
				if (!ent->free)
					ED_Free (ent);
			}
			memset (sv.loadgame_client_saved, 0, sizeof (sv.loadgame_client_saved));
			sv.loadgame = false;
			sv.loadgame_multiplayer = false;
			sv.paused = false;
			Mem_Free (start);
			start = NULL;
			Host_Error ("Inherited save marks player slot %i active but has no player payload", invalid_slot + 1);
			return;
		}

		sv.loadgame_client_edict_size = qcvm->edict_size;
		sv.loadgame_client_edicts = (byte *)Mem_Alloc (MAX_SCOREBOARD * qcvm->edict_size);
		memset (sv.loadgame_client_edicts, 0, MAX_SCOREBOARD * qcvm->edict_size);

		/* Merge every restored player's progression before reconnect/sign-on can
		 * expose any one player's state to the rest of the team. */
		for (i = 0; i < saved_maxclients; i++)
		{
			ent = EDICT_NUM_NO_CHECK (i + 1);
			if (!saved_active[i])
				continue;
			if (!saved_names[i][0] && ent->v.netname)
				q_strlcpy (saved_names[i], PR_GetString (ent->v.netname), sizeof (saved_names[i]));
			SV_CoopSharedMergeRestoredClient (ent);
		}

		for (i = 0; i < saved_maxclients; i++)
		{
			ent = EDICT_NUM_NO_CHECK (i + 1);
			if (saved_active[i])
			{
				Host_LoadgameSaveClientEdict (i, ent);
				sv.loadgame_client_saved[i] = true;
				sv.loadgame_client_name_required[i] = saved_name_required[i];
				q_strlcpy (sv.loadgame_client_names[i], saved_names[i], sizeof (sv.loadgame_client_names[i]));
				memcpy (sv.loadgame_client_spawn_parms[i], saved_spawn_parms[i],
					sizeof (sv.loadgame_client_spawn_parms[i]));
				sv.loadgame_client_colors[i] = saved_colors[i];
				sv.loadgame_client_old_frags[i] = saved_frags[i];
				svs.clients[i].colors = saved_colors[i];
				svs.clients[i].old_frags = saved_frags[i];
				memcpy (svs.clients[i].spawn_parms, saved_spawn_parms[i],
					sizeof (svs.clients[i].spawn_parms));
			}
			else
			{
				sv.loadgame_client_saved[i] = false;
				sv.loadgame_client_name_required[i] = false;
			}
		}
		if (!Host_LoadgameStageClientReferences ())
		{
			Mem_Free (start);
			start = NULL;
			Host_Error ("Inherited save has no room for pending player reference anchors");
			return;
		}
		for (i = 0; i < saved_maxclients; i++)
		{
			ent = EDICT_NUM_NO_CHECK (i + 1);
			/* Reserved client edicts stay reserved, but must not remain linked or
			 * carry the parsed copy while waiting for their owner to reconnect. */
			if (!ent->free)
				ED_Free (ent);
		}
		Host_LoadgameMaybeClearLoadedFlag ();
	}

	// The loading process purposefully bypassed the free-list
	// usage, so rebuild it now
	ED_RebuildFreeList (true);

	if (fastload)
	{
		sv.lastchecktime = 0.0;
		// Reset weapon interpolation on the next view update, even if its frame is unchanged.
		cl.viewent.model = NULL;
		memset (cl_dlights, 0, sizeof (cl_dlights));
		memset (cl_temp_entities, 0, sizeof (cl_temp_entities));
		memset (cl_beams, 0, sizeof (cl_beams));
		V_ResetBlend ();
		Fog_ResetFade ();
		R_ClearParticles ();
		PScript_ClearParticles (false);
		SCR_CenterPrintClear ();

		Send_Spawn_Info (svs.clients, true);
		SV_MetadataRearmClient (svs.clients);
	}

	Mem_Free (start);
	start = NULL;

	if (!inherited_load)
		for (i = 0; i < NUM_TOTAL_SPAWN_PARMS; i++)
			svs.clients->spawn_parms[i] = spawn_parms[i];

	PR_SwitchQCVM (NULL);

	if (cls.state != ca_dedicated && !fastload)
	{
		CL_EstablishConnection ("local", 0);
		Host_Reconnect_f ();
	}
	else
		SCR_EndLoadingPlaque ();

	if (strlen (savename) < sizeof (sv.lastsave) - 1)
		strcpy (sv.lastsave, savename);
}

//============================================================================

/*
======================
Host_Name_f
======================
*/
static void Host_Name_f (void)
{
	char newName[32];

	if (Cmd_Argc () == 1)
	{
		Con_Printf ("\"name\" is \"%s\"\n", cl_name.string);
		return;
	}
	if (Cmd_Argc () == 2)
		q_strlcpy (newName, Cmd_Argv (1), sizeof (newName));
	else
		q_strlcpy (newName, Cmd_Args (), sizeof (newName));
	newName[15] = 0; // client_t structure actually says name[32].

	if (cmd_source != src_client)
	{
		if (strcmp (cl_name.string, newName) == 0)
			return;
		if (cls.state == ca_connected && !cls.demoplayback)
		{
			cvar_t *vars[] = { &cl_name };
			const char *values[] = { newName };
			char tail[2048], reason[160] = "name update could not be admitted";
			if (!CL_PreflightUserinfoBatch (vars, values, 1,
				CL_USERINFO_TAIL_NAME, tail, sizeof (tail), reason, sizeof (reason)))
			{
				Con_Warning ("Name unchanged: %s.\n", reason);
				return;
			}
			Cvar_Set ("_cl_name", newName);
			CL_AppendUserinfoCommand (tail);
			return;
		}
		Cvar_Set ("_cl_name", newName);
		return;
	}

	// set the name into the userinfo, otherwise SV_DecodeUserInfo resets
	// it to "unnamed" as soon as another key (e.g. topcolor) is updated
	SV_UpdateInfo ((host_client - svs.clients) + 1, "name", newName);
}

static void Host_Say (qboolean teamonly)
{
	int			j;
	client_t   *client;
	client_t   *save;
	const char *p;
	char		text[MAXCMDLINE], *p2;
	qboolean	quoted;
	qboolean	fromServer = false;

	if (cmd_source == src_command)
	{
		if (cls.state != ca_dedicated)
		{
			Cmd_ForwardToServer ();
			return;
		}
		fromServer = true;
		teamonly = false;
	}

	if (Cmd_Argc () < 2)
		return;

	save = host_client;

	p = Cmd_Args ();
	// remove quotes if present
	quoted = false;
	if (*p == '\"')
	{
		p++;
		quoted = true;
	}
	// turn on color set 1
	if (!fromServer)
		q_snprintf (text, sizeof (text), "\001%s: %s", save->name, p);
	else
		q_snprintf (text, sizeof (text), "\001<%s> %s", hostname.string, p);

	// check length & truncate if necessary
	j = (int)strlen (text);
	if (j >= (int)sizeof (text) - 1)
	{
		text[sizeof (text) - 2] = '\n';
		text[sizeof (text) - 1] = '\0';
	}
	else
	{
		p2 = text + j;
		while ((const char *)p2 > (const char *)text && (p2[-1] == '\r' || p2[-1] == '\n' || (p2[-1] == '\"' && quoted)))
		{
			if (p2[-1] == '\"' && quoted)
				quoted = false;
			p2[-1] = '\0';
			p2--;
		}
		p2[0] = '\n';
		p2[1] = '\0';
	}

	for (j = 0, client = svs.clients; j < svs.maxclients; j++, client++)
	{
		if (!client || !client->active || !client->spawned)
			continue;
		if (teamplay.value && teamonly && client->edict->v.team != save->edict->v.team)
			continue;
		host_client = client;
		SV_ClientPrintf ("%s", text);
	}
	host_client = save;

	if (cls.state == ca_dedicated)
		Sys_Printf ("%s", &text[1]);
}

static void Host_Say_f (void)
{
	Host_Say (false);
}

static void Host_Say_Team_f (void)
{
	Host_Say (true);
}

static void Host_Tell_f (void)
{
	int			j;
	client_t   *client;
	client_t   *save;
	const char *p;
	char		text[MAXCMDLINE], *p2;
	qboolean	quoted;

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (Cmd_Argc () < 3)
		return;

	p = Cmd_Args ();
	// remove quotes if present
	quoted = false;
	if (*p == '\"')
	{
		p++;
		quoted = true;
	}
	q_snprintf (text, sizeof (text), "%s: %s", host_client->name, p);

	// check length & truncate if necessary
	j = (int)strlen (text);
	if (j >= (int)sizeof (text) - 1)
	{
		text[sizeof (text) - 2] = '\n';
		text[sizeof (text) - 1] = '\0';
	}
	else
	{
		p2 = text + j;
		while ((const char *)p2 > (const char *)text && (p2[-1] == '\r' || p2[-1] == '\n' || (p2[-1] == '\"' && quoted)))
		{
			if (p2[-1] == '\"' && quoted)
				quoted = false;
			p2[-1] = '\0';
			p2--;
		}
		p2[0] = '\n';
		p2[1] = '\0';
	}

	save = host_client;
	for (j = 0, client = svs.clients; j < svs.maxclients; j++, client++)
	{
		if (!client->active || !client->spawned)
			continue;
		if (q_strcasecmp (client->name, Cmd_Argv (1)))
			continue;
		host_client = client;
		SV_ClientPrintf ("%s", text);
		break;
	}
	host_client = save;
}

/*
==================
Host_Color_f
==================
*/
static void Host_Color_f (void)
{
	const char *top, *bottom;

	if (Cmd_Argc () == 1)
	{
		// TODO : do better and print color names instead like QSS ?
		Con_Printf ("\"color\" is \"%i %i\"\n", (int)cl_topcolor.value, (int)cl_bottomcolor.value);
		Con_Printf ("color <0-13> [0-13]\n");
		return;
	}

	if (Cmd_Argc () == 2)
		top = bottom = Cmd_Argv (1);
	else
	{
		top = Cmd_Argv (1);
		bottom = Cmd_Argv (2);
	}

	if (cmd_source != src_client)
	{
		if (cls.state == ca_connected && !cls.demoplayback)
		{
			cvar_t *vars[] = { &cl_topcolor, &cl_bottomcolor };
			const char *values[] = { top, bottom };
			char tail[2048], reason[160] = "color update could not be admitted";
			if (!CL_PreflightUserinfoBatch (vars, values, 2,
				CL_USERINFO_TAIL_COLOR, tail, sizeof (tail), reason, sizeof (reason)))
			{
				Con_Warning ("Colors unchanged: %s.\n", reason);
				return;
			}
			Cvar_Set ("topcolor", top);
			Cvar_Set ("bottomcolor", bottom);
			CL_AppendUserinfoCommand (tail);
			return;
		}
		Cvar_Set ("topcolor", top);
		Cvar_Set ("bottomcolor", bottom);
		return;
	}

	SV_UpdateInfo ((host_client - svs.clients) + 1, "topcolor", top);
	SV_UpdateInfo ((host_client - svs.clients) + 1, "bottomcolor", bottom);
}

/*
==================
Host_Kill_f
==================
*/
static void Host_Kill_f (void)
{
	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (sv_player->v.health <= 0)
	{
		SV_ClientPrintf ("Can't suicide -- already dead!\n");
		return;
	}

	SV_CoopRespawnRunClientKill (sv_player);
}

/*
==================
Host_Pause_f
==================
*/
static void Host_Pause_f (void)
{
	// ericw -- demo pause support (inspired by MarkV)
	if (cls.demoplayback)
	{
		cls.demopaused = !cls.demopaused;
		cl.paused = cls.demopaused;
		if (cls.demospeed == 0.f && !cls.demopaused)
			cls.demospeed = 1.f;
		return;
	}

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!pausable.value)
		SV_ClientPrintf ("Pause not allowed.\n");
	else
	{
		sv.paused ^= 1;

		if (sv.paused)
		{
			SV_BroadcastPrintf ("%s paused the game\n", PR_GetString (sv_player->v.netname));
		}
		else
		{
			SV_BroadcastPrintf ("%s unpaused the game\n", PR_GetString (sv_player->v.netname));
		}

		SV_SendPauseNotifications ();
	}
}

//===========================================================================

/*
==================
Host_PreSpawn_f
==================
*/
static void Host_PreSpawn_f (void)
{
	if (cmd_source != src_client)
	{
		Con_Printf ("prespawn is not valid from the console\n");
		return;
	}

	if (host_client->spawned)
	{
		Con_Printf ("prespawn not valid -- already spawned\n");
		return;
	}

	// A repeated request cannot reset an envelope still owned by transport.
	if (host_client->signon_chunk_pending)
	{
		Con_Printf ("prespawn still awaiting reliable send\n");
		return;
	}

	// will start splurging out prespawn data
	host_client->sendsignon = 2;
	host_client->signonidx = 0;
	host_client->signon_chunk_pending = false;
}

/*
==================
Host_Spawn_f
==================
*/
static void Host_Spawn_f (void)
{
	int		 i;
	int		 clientnum;
	int		 saved_clientnum;
	edict_t *ent;
	edict_t *saved_ent;
	qboolean inherited_spawn;
	qboolean saved_dead;
	qboolean restored_living = false;
	qboolean initial_spawn_client;

	if (cmd_source != src_client)
	{
		Con_Printf ("spawn is not valid from the console\n");
		return;
	}

	if (host_client->spawned)
	{
		Con_Printf ("Spawn not valid -- already spawned\n");
		return;
	}

	host_client->knowntoqc = true;
	host_client->lastmovetime = qcvm->time;
	clientnum = (int)(host_client - svs.clients);
	initial_spawn_client = clientnum >= 0 && clientnum < MAX_SCOREBOARD &&
		svs.coop_initial_spawn_client[clientnum];
	inherited_spawn = host_client->spawn_parms_pending;
	if (inherited_spawn)
	{
		saved_clientnum = Host_LoadgameFindSavedClientForSpawn (clientnum, host_client->name);
		saved_ent = saved_clientnum >= 0 ? Host_LoadgameSavedClientEdict (saved_clientnum) : NULL;
		saved_dead = saved_ent && (saved_ent->v.health <= 0 || saved_ent->v.deadflag != DEAD_NO);
		host_client->spawn_parms_pending = false;

		if (saved_clientnum >= 0)
		{
			memcpy (host_client->spawn_parms, sv.loadgame_client_spawn_parms[saved_clientnum],
				sizeof (host_client->spawn_parms));
			host_client->colors = sv.loadgame_client_colors[saved_clientnum];
			host_client->old_frags = sv.loadgame_client_old_frags[saved_clientnum];
		}

		ent = host_client->edict;
		if (saved_clientnum >= 0 && !saved_dead)
		{
			/* Restore only the parsed QuakeC payload and saved alpha. Engine
			 * edict metadata, area links, and retain counts remain map-owned. */
			Host_LoadgameRestoreClientEdict (saved_clientnum, ent);
			ent->v.netname = PR_SetEngineString (host_client->name);
			ent->v.colormap = NUM_FOR_EDICT (ent);
			ent->v.team = (host_client->colors & 15) + 1;
			ent->v.frags = (float)host_client->old_frags;
			SV_CoopSharedApplyToJoiningClient (ent);
			Host_LoadgameResolveClientReferences (saved_clientnum, ent);
			SV_LinkEdict (ent, false);
			Host_LoadgameClearSavedClient (saved_clientnum);
			Host_LoadgameMaybeClearLoadedFlag ();
			if (clientnum >= 0 && clientnum < MAX_SCOREBOARD)
				svs.coop_initial_spawn_client[clientnum] = false;
			restored_living = true;
		}
		else
		{
			/* Dead saved clients pass through PutClientInServer before inventory
			 * restoration. New players get SetNewParms once after identity matching. */
			ent->free = false;
			memset (&ent->v, 0, qcvm->progs->entityfields * 4);
			ent->v.colormap = NUM_FOR_EDICT (ent);
			ent->v.team = (host_client->colors & 15) + 1;
			ent->v.netname = PR_SetEngineString (host_client->name);

			if (saved_clientnum < 0)
			{
				pr_global_struct->self = EDICT_TO_PROG (ent);
				PR_ExecuteProgram (pr_global_struct->SetNewParms);
				Host_LoadgameGetSpawnParms (host_client->spawn_parms);
			}

			// copy spawn parms out of the client_t
			for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
				(&pr_global_struct->parm1)[i] = host_client->spawn_parms[i];
			if (pr_checkextension.value)
			{ // extended spawn parms
				for (; i < NUM_TOTAL_SPAWN_PARMS; i++)
				{
					ddef_t *g = ED_FindGlobal (va ("parm%i", i + 1));
					if (g)
						qcvm->globals[g->ofs] = host_client->spawn_parms[i];
				}
			}
			// call the spawn function
			pr_global_struct->time = qcvm->time;
			pr_global_struct->self = EDICT_TO_PROG (sv_player);
			PR_ExecuteProgram (pr_global_struct->ClientConnect);

			if ((Sys_DoubleTime () - NET_QSocketGetTime (host_client->netconnection)) <= qcvm->time)
				Sys_Printf ("%s entered the game\n", host_client->name);

			PR_ExecuteProgram (pr_global_struct->PutClientInServer);
			if (saved_clientnum >= 0)
			{
				if (!SV_CoopRespawnRestoreSavedInventory (ent, saved_ent))
					return;
				ent->alpha = sv.loadgame_client_alpha[saved_clientnum];
				ent->v.frags = (float)host_client->old_frags;
				Host_LoadgameResolveClientReferences (saved_clientnum, ent);
				Host_LoadgameClearSavedClient (saved_clientnum);
				Host_LoadgameMaybeClearLoadedFlag ();
			}
			else
				SV_CoopSharedApplyToJoiningClient (ent);
			if (clientnum >= 0 && clientnum < MAX_SCOREBOARD)
				svs.coop_initial_spawn_client[clientnum] = false;
			if ((svs.coop_loadgame_late_join_spawns_near || !initial_spawn_client) &&
				isfinite (sv_coop_respawn_near_player.value) &&
				SV_CoopFeatureEnabled (&sv_coop_respawn_near_player, true))
				SV_CoopRespawnPlaceNearPlayer (ent);
		}
		sv.paused = false; // the first completed spawn resumes the loaded world
	}
	else if (sv.loadgame)
	{
		// Preserve the stock v5/KEX loaded-edict behavior.
		sv.paused = false;
	}
	else
	{
		// set up the edict
		ent = host_client->edict;

		ent->free = false;
		memset (&ent->v, 0, qcvm->progs->entityfields * 4);
		ent->v.colormap = NUM_FOR_EDICT (ent);
		ent->v.team = (host_client->colors & 15) + 1;
		ent->v.netname = PR_SetEngineString (host_client->name);

		// copy spawn parms out of the client_t
		for (i = 0; i < NUM_BASIC_SPAWN_PARMS; i++)
			(&pr_global_struct->parm1)[i] = host_client->spawn_parms[i];
		if (pr_checkextension.value)
		{ // extended spawn parms
			for (; i < NUM_TOTAL_SPAWN_PARMS; i++)
			{
				ddef_t *g = ED_FindGlobal (va ("parm%i", i + 1));
				if (g)
					qcvm->globals[g->ofs] = host_client->spawn_parms[i];
			}
		}
		// call the spawn function
		pr_global_struct->time = qcvm->time;
		pr_global_struct->self = EDICT_TO_PROG (sv_player);
		PR_ExecuteProgram (pr_global_struct->ClientConnect);

		if ((Sys_DoubleTime () - NET_QSocketGetTime (host_client->netconnection)) <= qcvm->time)
			Sys_Printf ("%s entered the game\n", host_client->name);

		PR_ExecuteProgram (pr_global_struct->PutClientInServer);
		/* A new co-op player inherits accepted team progression after QuakeC
		 * initializes its own inventory. Saved clients use the inherited path. */
		SV_CoopSharedApplyToJoiningClient (ent);
		if (clientnum >= 0 && clientnum < MAX_SCOREBOARD)
			svs.coop_initial_spawn_client[clientnum] = false;
		if (!initial_spawn_client && isfinite (sv_coop_respawn_near_player.value) &&
			SV_CoopFeatureEnabled (&sv_coop_respawn_near_player, true))
			SV_CoopRespawnPlaceNearPlayer (ent);
	}

	Send_Spawn_Info (host_client, inherited_spawn ? restored_living : sv.loadgame);
	SV_MetadataRearmClient (host_client);
	host_client->sendsignon = PRESPAWN_SPAWN_METADATA;
}

// Readiness is explicit; advertising an extension alone never activates it.
static void Host_EnableCSQC_f (void)
{
	if (cmd_source == src_client)
		SV_SetCSQCActive (host_client, true);
}

static void Host_DisableCSQC_f (void)
{
	if (cmd_source == src_client)
		SV_SetCSQCActive (host_client, false);
}

/*
==================
Host_Begin_f
==================
*/
static void Host_Begin_f (void)
{
	if (cmd_source != src_client)
	{
		Con_Printf ("begin is not valid from the console\n");
		return;
	}

	if (!host_client->spawned)
	{
		SV_PrivateWalkTrialSelectAtBegin (host_client);
		host_client->spawned = true;
	}
}

/* The wheel sends only a slot number. Resolve the live client on the server
 * at execution time; a scoreboard name is never authority for relocation. */
static void Host_CoopTeleportPlayer_f (void)
{
	client_t *target;
	char *end;
	long slot;

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!coop.value || pr_global_struct->deathmatch || !host_client ||
		!host_client->active || !host_client->spawned || !sv_player ||
		Cmd_Argc () != 2)
		return;
	errno = 0;
	slot = strtol (Cmd_Argv (1), &end, 10);
	if (errno || !end || *end || slot < 1 || slot > svs.maxclients)
		return;
	target = &svs.clients[slot - 1];
	if (target == host_client || !target->active || !target->spawned ||
		!target->edict)
		return;
	if (!SV_CoopRespawnTeleportToPlayer (sv_player, target->edict))
		SV_ClientPrintf ("No safe teleport spot near %s\n", target->name);
}

static edict_t *Host_CoopFindSpawnClass (const char *classname)
{
	for (int i = svs.maxclients + 1; i < qcvm->num_edicts; ++i)
	{
		edict_t *ent = EDICT_NUM (i);
		if (!ent->free && ent->v.classname &&
			!q_strcasecmp (PR_GetString (ent->v.classname), classname))
			return ent;
	}
	return NULL;
}

/* Preserve the mod's spawn choice. The fallback is used only when QuakeC
 * supplies no usable spawn, as in the inherited wheel command. */
static qboolean Host_CoopSelectSpawnPoint (edict_t *player, edict_t **result)
{
	edict_t *spawn = NULL;
	int spawnprog = 0;

	if (!result || !SV_CoopSelectSpawnPoint (player, &spawnprog))
		return false;
	if (spawnprog > svs.maxclients * qcvm->edict_size &&
		spawnprog < qcvm->num_edicts * qcvm->edict_size &&
		spawnprog % qcvm->edict_size == 0)
	{
		spawn = PROG_TO_EDICT (spawnprog);
		if (spawn->free)
			spawn = NULL;
	}
	if (!spawn)
		spawn = Host_CoopFindSpawnClass ("info_player_coop");
	if (!spawn)
		spawn = Host_CoopFindSpawnClass ("info_player_start");
	*result = spawn;
	return true;
}

static void Host_CoopTeleportSpawn_f (void)
{
	edict_t *player, *spawn;

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}
	if (!coop.value || pr_global_struct->deathmatch || !host_client ||
		!host_client->active || !host_client->spawned || !sv_player ||
		sv_player->v.health <= 0 || sv_player->v.deadflag != DEAD_NO ||
		sv_player->v.solid == SOLID_NOT)
		return;
	player = sv_player;
	if (!Host_CoopSelectSpawnPoint (player, &spawn))
		return;
	if (!spawn)
	{
		SV_ClientPrintf ("No player spawn point is available\n");
		return;
	}
	if (!SV_CoopRespawnTeleportToSpawn (player, spawn))
		SV_ClientPrintf ("No safe player spawn position is available\n");
}

//===========================================================================

/*
==================
Host_Kick_f

Kicks a user off of the server
==================
*/
static void Host_Kick_f (void)
{
	const char *who;
	const char *message = NULL;
	client_t   *save;
	int			i;
	qboolean	byNumber = false;

	if (cmd_source != src_client)
	{
		if (!sv.active)
		{
			Cmd_ForwardToServer ();
			return;
		}
	}
	else if (pr_global_struct->deathmatch)
		return;

	save = host_client;

	if (Cmd_Argc () > 2 && strcmp (Cmd_Argv (1), "#") == 0)
	{
		i = atof (Cmd_Argv (2)) - 1;
		if (i < 0 || i >= svs.maxclients)
			return;
		if (!svs.clients[i].active)
			return;
		host_client = &svs.clients[i];
		byNumber = true;
	}
	else
	{
		for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
		{
			if (!host_client->active)
				continue;
			if (q_strcasecmp (host_client->name, Cmd_Argv (1)) == 0)
				break;
		}
	}

	if (i < svs.maxclients)
	{
		if (cmd_source != src_client)
			if (cls.state == ca_dedicated)
				who = "Console";
			else
				who = cl_name.string;
		else
			who = save->name;

		// can't kick yourself!
		if (host_client == save)
			return;

		if (Cmd_Argc () > 2)
		{
			message = COM_Parse (Cmd_Args ());
			if (byNumber)
			{
				message++;				// skip the #
				while (*message == ' ') // skip white space
					message++;
				message += strlen (Cmd_Argv (2)); // skip the number
			}
			while (*message && *message == ' ')
				message++;
		}
		if (message)
			SV_ClientPrintf ("Kicked by %s: %s\n", who, message);
		else
			SV_ClientPrintf ("Kicked by %s\n", who);
		SV_DropClient (false);
	}

	host_client = save;
}

/*
===============================================================================

DEBUGGING TOOLS

===============================================================================
*/

/*
==================
Host_Give_f
==================
*/
static void Host_Give_f (void)
{
	const char *t;
	int			v;
	eval_t	   *val;

	if (cmd_source != src_client)
	{
		Cmd_ForwardToServer ();
		return;
	}

	if (pr_global_struct->deathmatch)
		return;

	t = Cmd_Argv (1);
	v = atoi (Cmd_Argv (2));

	if (strcmp (t, "all") == 0)
		sv_player->v.impulse = 9;
	else
	{
		switch (t[0])
		{
		case '0':
		case '1':
		case '2':
		case '3':
		case '4':
		case '5':
		case '6':
		case '7':
		case '8':
		case '9':
			// MED 01/04/97 added hipnotic give stuff
			if (hipnotic)
			{
				if (t[0] == '6')
				{
					if (t[1] == 'a')
						sv_player->v.items = (int)sv_player->v.items | HIT_PROXIMITY_GUN;
					else
						sv_player->v.items = (int)sv_player->v.items | IT_GRENADE_LAUNCHER;
				}
				else if (t[0] == '9')
					sv_player->v.items = (int)sv_player->v.items | HIT_LASER_CANNON;
				else if (t[0] == '0')
					sv_player->v.items = (int)sv_player->v.items | HIT_MJOLNIR;
				else if (t[0] >= '2')
					sv_player->v.items = (int)sv_player->v.items | (IT_SHOTGUN << (t[0] - '2'));
			}
			else
			{
				if (t[0] >= '2')
					sv_player->v.items = (int)sv_player->v.items | (IT_SHOTGUN << (t[0] - '2'));
			}
			break;

		case 's':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_shells1"));
				if (val)
					val->_float = v;
			}
			sv_player->v.ammo_shells = v;
			break;

		case 'n':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_nails1"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon <= IT_LIGHTNING)
						sv_player->v.ammo_nails = v;
				}
			}
			else
			{
				sv_player->v.ammo_nails = v;
			}
			break;

		case 'l':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_lava_nails"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon > IT_LIGHTNING)
						sv_player->v.ammo_nails = v;
				}
			}
			break;

		case 'r':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_rockets1"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon <= IT_LIGHTNING)
						sv_player->v.ammo_rockets = v;
				}
			}
			else
			{
				sv_player->v.ammo_rockets = v;
			}
			break;

		case 'm':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_multi_rockets"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon > IT_LIGHTNING)
						sv_player->v.ammo_rockets = v;
				}
			}
			break;

		case 'h':
			sv_player->v.health = v;
			break;

		case 'c':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_cells1"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon <= IT_LIGHTNING)
						sv_player->v.ammo_cells = v;
				}
			}
			else
			{
				sv_player->v.ammo_cells = v;
			}
			break;

		case 'p':
			if (rogue)
			{
				val = GetEdictFieldValue (sv_player, ED_FindFieldOffset ("ammo_plasma"));
				if (val)
				{
					val->_float = v;
					if (sv_player->v.weapon > IT_LIGHTNING)
						sv_player->v.ammo_cells = v;
				}
			}
			break;

		// johnfitz -- give armour
		case 'a':
			if (v > 150)
			{
				sv_player->v.armortype = 0.8;
				sv_player->v.armorvalue = v;
				sv_player->v.items = sv_player->v.items - ((int)(sv_player->v.items) & (int)(IT_ARMOR1 | IT_ARMOR2 | IT_ARMOR3)) + IT_ARMOR3;
			}
			else if (v > 100)
			{
				sv_player->v.armortype = 0.6;
				sv_player->v.armorvalue = v;
				sv_player->v.items = sv_player->v.items - ((int)(sv_player->v.items) & (int)(IT_ARMOR1 | IT_ARMOR2 | IT_ARMOR3)) + IT_ARMOR2;
			}
			else if (v >= 0)
			{
				sv_player->v.armortype = 0.3;
				sv_player->v.armorvalue = v;
				sv_player->v.items = sv_player->v.items - ((int)(sv_player->v.items) & (int)(IT_ARMOR1 | IT_ARMOR2 | IT_ARMOR3)) + IT_ARMOR1;
			}
			break;
			// johnfitz

		case 'k':
			sv_player->v.items = (int)sv_player->v.items | (int)(IT_KEY1 | IT_KEY2);
			break;
		}
	}

	// johnfitz -- update currentammo to match new ammo (so statusbar updates correctly)
	switch ((int)(sv_player->v.weapon))
	{
	case IT_SHOTGUN:
	case IT_SUPER_SHOTGUN:
		sv_player->v.currentammo = sv_player->v.ammo_shells;
		break;
	case IT_NAILGUN:
	case IT_SUPER_NAILGUN:
	case RIT_LAVA_SUPER_NAILGUN:
		sv_player->v.currentammo = sv_player->v.ammo_nails;
		break;
	case IT_GRENADE_LAUNCHER:
	case IT_ROCKET_LAUNCHER:
	case RIT_MULTI_GRENADE:
	case RIT_MULTI_ROCKET:
		sv_player->v.currentammo = sv_player->v.ammo_rockets;
		break;
	case IT_LIGHTNING:
	case HIT_LASER_CANNON:
	case HIT_MJOLNIR:
		sv_player->v.currentammo = sv_player->v.ammo_cells;
		break;
	case RIT_LAVA_NAILGUN: // same as IT_AXE
		if (rogue)
			sv_player->v.currentammo = sv_player->v.ammo_nails;
		break;
	case RIT_PLASMA_GUN: // same as HIT_PROXIMITY_GUN
		if (rogue)
			sv_player->v.currentammo = sv_player->v.ammo_cells;
		if (hipnotic)
			sv_player->v.currentammo = sv_player->v.ammo_rockets;
		break;
	}
	// johnfitz
}

static qboolean Host_AdminClientActive (client_t *client)
{
	return client && client->active && client->edict && !client->edict->free;
}

static qboolean Host_AdminClientUnchanged (client_t *client,
	struct qsocket_s *socket, edict_t *edict)
{
	return Host_AdminClientActive (client) && client->netconnection == socket &&
		client->edict == edict;
}

static client_t *Host_FindClientByCommandArgs (int firstarg)
{
	int i;

	if (Cmd_Argc () <= firstarg)
	{
		for (i = 0; i < svs.maxclients; i++)
			if (Host_AdminClientActive (&svs.clients[i]))
				return &svs.clients[i];
		return NULL;
	}

	if (Cmd_Argc () > firstarg + 1 && !strcmp (Cmd_Argv (firstarg), "#"))
	{
		i = atoi (Cmd_Argv (firstarg + 1)) - 1;
		if (i < 0 || i >= svs.maxclients ||
			!Host_AdminClientActive (&svs.clients[i]))
			return NULL;
		return &svs.clients[i];
	}

	for (i = 0; i < svs.maxclients; i++)
	{
		if (!Host_AdminClientActive (&svs.clients[i]))
			continue;
		if (!q_strcasecmp (svs.clients[i].name, Cmd_Argv (firstarg)))
			return &svs.clients[i];
	}

	return NULL;
}

static eval_t *Host_GiveAllField (edict_t *ent, const char *name, int *type)
{
	ddef_t *def = ED_FindField (name);

	if (!def)
		return NULL;
	*type = def->type & ~DEF_SAVEGLOBAL;
	return GetEdictFieldValue (ent, def->ofs);
}

static void Host_GiveAllAmmoFloor (edict_t *ent, const char *name, float floor)
{
	eval_t *val;
	int type;

	val = Host_GiveAllField (ent, name, &type);
	if (val && type == ev_float)
		val->_float = q_max (val->_float, floor);
}

static void Host_GiveAllFallback (client_t *client)
{
	const int stock_weapon_bits =
		IT_SHOTGUN | IT_SUPER_SHOTGUN | IT_NAILGUN | IT_SUPER_NAILGUN |
		IT_GRENADE_LAUNCHER | IT_ROCKET_LAUNCHER | IT_LIGHTNING;
	eval_t *val;
	int type, weapon_bits;

	sv_player = client->edict;
	weapon_bits = stock_weapon_bits | (rogue ? RIT_AXE : IT_AXE);
	if (rogue)
		weapon_bits |= RIT_LAVA_NAILGUN | RIT_LAVA_SUPER_NAILGUN |
			RIT_MULTI_GRENADE | RIT_MULTI_ROCKET | RIT_PLASMA_GUN;
	if (hipnotic)
		weapon_bits |= HIT_PROXIMITY_GUN | HIT_LASER_CANNON | HIT_MJOLNIR;
	weapon_bits |= SV_DeclaredWeaponBits ();

	sv_player->v.items = (int)sv_player->v.items | weapon_bits;
	val = Host_GiveAllField (sv_player, "weapons", &type);
	if (val && type == ev_ext_integer)
		val->_int |= weapon_bits;
	else if (val && type == ev_float)
		val->_float = (float)((int)val->_float | weapon_bits);

	sv_player->v.weapon = IT_SHOTGUN;
	sv_player->v.ammo_shells = q_max (sv_player->v.ammo_shells, 100);
	sv_player->v.ammo_nails = q_max (sv_player->v.ammo_nails, 200);
	sv_player->v.ammo_rockets = q_max (sv_player->v.ammo_rockets, 100);
	sv_player->v.ammo_cells = q_max (sv_player->v.ammo_cells, 100);
	sv_player->v.currentammo = sv_player->v.ammo_shells;

	Host_GiveAllAmmoFloor (sv_player, "ammo_shells1", 100);
	Host_GiveAllAmmoFloor (sv_player, "ammo_nails1", 200);
	Host_GiveAllAmmoFloor (sv_player, "ammo_rockets1", 100);
	Host_GiveAllAmmoFloor (sv_player, "ammo_cells1", 100);
	Host_GiveAllAmmoFloor (sv_player, "ammo_lava_nails", 200);
	Host_GiveAllAmmoFloor (sv_player, "ammo_multi_rockets", 100);
	Host_GiveAllAmmoFloor (sv_player, "ammo_plasma", 100);
}

static qboolean Host_GiveAllClient (client_t *client)
{
	client_t *old_host_client;
	edict_t *old_sv_player, *target_edict;
	struct qsocket_s *target_socket;
	dfunction_t *func;
	int saved_self, saved_other, saved_argc, saved_return[3];
	float saved_time;
	qboolean callback, unchanged;

	if (!Host_AdminClientActive (client))
		return false;

	old_host_client = host_client;
	old_sv_player = sv_player;
	target_socket = client->netconnection;
	target_edict = client->edict;
	host_client = client;
	sv_player = target_edict;

	func = ED_FindFunction ("GiveAllCommand");
	callback = func && func->numparms == 0 && func->first_statement > 0 &&
		func->first_statement < qcvm->progs->numstatements;
	if (callback)
	{
		saved_self = pr_global_struct->self;
		saved_other = pr_global_struct->other;
		saved_time = pr_global_struct->time;
		saved_argc = qcvm->argc;
		memcpy (saved_return, &qcvm->globals[OFS_RETURN], sizeof (saved_return));
		pr_global_struct->self = EDICT_TO_PROG (target_edict);
		pr_global_struct->time = qcvm->time;
		qcvm->argc = 0;
		PR_ExecuteProgram (func - qcvm->functions);
		pr_global_struct->self = saved_self;
		pr_global_struct->other = saved_other;
		pr_global_struct->time = saved_time;
		qcvm->argc = saved_argc;
		memcpy (&qcvm->globals[OFS_RETURN], saved_return, sizeof (saved_return));
	}
	else
	{
		Host_GiveAllFallback (client);
	}

	unchanged = Host_AdminClientUnchanged (client, target_socket, target_edict);
	if (unchanged)
		SV_CoopRespawnRefreshClientInventory (target_edict);
	host_client = old_host_client;
	sv_player = old_sv_player;
	return unchanged;
}

static void Host_SV_GiveAll_f (void)
{
	client_t *client;
	qcvm_t *old_qcvm;
	int i, count = 0;

	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("sv_giveall: no active server\n");
		return;
	}

	old_qcvm = qcvm;
	if (qcvm != &sv.qcvm)
	{
		if (qcvm)
			PR_SwitchQCVM (NULL);
		PR_SwitchQCVM (&sv.qcvm);
	}

	if (Cmd_Argc () > 1 && !q_strcasecmp (Cmd_Argv (1), "all"))
	{
		for (i = 0; i < svs.maxclients; i++)
		{
			client = &svs.clients[i];
			if (!Host_GiveAllClient (client))
				continue;
			Con_Printf ("sv_giveall: gave all weapons/ammo to %s\n", client->name);
			count++;
		}
	}
	else
	{
		client = Host_FindClientByCommandArgs (1);
		if (Host_GiveAllClient (client))
		{
			Con_Printf ("sv_giveall: gave all weapons/ammo to %s\n", client->name);
			count++;
		}
	}

	if (!count)
		Con_Printf ("sv_giveall: no matching active client\n");

	if (qcvm != old_qcvm)
	{
		PR_SwitchQCVM (NULL);
		if (old_qcvm)
			PR_SwitchQCVM (old_qcvm);
	}
}

static qboolean Host_ParseGiveKeysKind (const char *arg, int *key_flags)
{
	if (!arg || !arg[0])
		return false;
	if (!q_strcasecmp (arg, "silver") || !q_strcasecmp (arg, "key1"))
		*key_flags = SV_COOP_GIVEKEYS_SILVER;
	else if (!q_strcasecmp (arg, "gold") || !q_strcasecmp (arg, "key2"))
		*key_flags = SV_COOP_GIVEKEYS_GOLD;
	else if (!q_strcasecmp (arg, "all") || !q_strcasecmp (arg, "both") ||
		!q_strcasecmp (arg, "keys"))
		*key_flags = SV_COOP_GIVEKEYS_ALL;
	else
		return false;
	return true;
}

static const char *Host_GiveKeysKindName (int key_flags)
{
	if (key_flags == SV_COOP_GIVEKEYS_SILVER)
		return "silver key(s)";
	if (key_flags == SV_COOP_GIVEKEYS_GOLD)
		return "gold key(s)";
	return "all door keys";
}

static qboolean Host_GiveKeysClient (client_t *client, int key_flags)
{
	client_t *old_host_client;
	edict_t *old_sv_player, *target_edict;
	struct qsocket_s *target_socket;
	qboolean given, unchanged;

	if (!Host_AdminClientActive (client) || !client->spawned ||
		client->edict->v.health <= 0)
		return false;

	old_host_client = host_client;
	old_sv_player = sv_player;
	target_socket = client->netconnection;
	target_edict = client->edict;
	host_client = client;
	sv_player = target_edict;
	given = SV_CoopGiveKeys (target_edict, key_flags);
	unchanged = Host_AdminClientUnchanged (client, target_socket, target_edict);
	if (given && unchanged)
		SV_CoopRespawnRefreshClientInventory (target_edict);
	host_client = old_host_client;
	sv_player = old_sv_player;
	return given && unchanged;
}

static void Host_SV_GiveKeys_f (void)
{
	client_t *client;
	edict_t *granted_source = NULL;
	edict_t *granted_edicts[MAX_SCOREBOARD];
	struct qsocket_s *granted_sockets[MAX_SCOREBOARD];
	qcvm_t *old_qcvm;
	int i, count = 0, key_flags = SV_COOP_GIVEKEYS_ALL;
	int kind_arg;
	qboolean all_players = false;

	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("sv_givekeys: no active server\n");
		return;
	}

	if (Cmd_Argc () > 1 && !q_strcasecmp (Cmd_Argv (1), "all"))
	{
		all_players = true;
		kind_arg = 2;
	}
	else
	{
		kind_arg = Cmd_Argc () > 1 && !strcmp (Cmd_Argv (1), "#") ? 3 : 2;
	}
	if (Cmd_Argc () > kind_arg &&
		!Host_ParseGiveKeysKind (Cmd_Argv (kind_arg), &key_flags))
	{
		Con_Printf ("usage: sv_givekeys [playername | # slot | all] "
			"[silver | gold | all]\n");
		return;
	}

	old_qcvm = qcvm;
	if (qcvm != &sv.qcvm)
	{
		if (qcvm)
			PR_SwitchQCVM (NULL);
		PR_SwitchQCVM (&sv.qcvm);
	}

	if (all_players)
	{
		for (i = 0; i < svs.maxclients; ++i)
		{
			client = &svs.clients[i];
			if (!Host_GiveKeysClient (client, key_flags))
				continue;
			Con_Printf ("sv_givekeys: gave %s to %s\n",
				Host_GiveKeysKindName (key_flags), client->name);
			granted_edicts[count] = client->edict;
			granted_sockets[count] = client->netconnection;
			count++;
		}
	}
	else
	{
		client = Host_FindClientByCommandArgs (1);
		if (Host_GiveKeysClient (client, key_flags))
		{
			Con_Printf ("sv_givekeys: gave %s to %s\n",
				Host_GiveKeysKindName (key_flags), client->name);
			granted_edicts[count] = client->edict;
			granted_sockets[count] = client->netconnection;
			count++;
		}
	}

	if (!count)
		Con_Printf ("sv_givekeys: no matching active client\n");
	/* Keep the reference's last successful source when it survives. */
	for (i = count - 1; i >= 0; --i)
	{
		int slot = NUM_FOR_EDICT (granted_edicts[i]) - 1;
		if (slot < 0 || slot >= svs.maxclients)
			continue;
		client = &svs.clients[slot];
		if (Host_AdminClientUnchanged (client, granted_sockets[i], granted_edicts[i]) &&
			client->spawned && client->edict->v.health > 0 &&
			client->edict->v.deadflag == DEAD_NO)
		{
			granted_source = granted_edicts[i];
			break;
		}
	}
	if (granted_source)
		SV_CoopSharedRebuildGrantedKeys (granted_source);

	if (qcvm != old_qcvm)
	{
		PR_SwitchQCVM (NULL);
		if (old_qcvm)
			PR_SwitchQCVM (old_qcvm);
	}
}

static qboolean Host_ParseServerCheatValue (int arg, qboolean default_value)
{
	if (Cmd_Argc () <= arg)
		return default_value;
	return atof (Cmd_Argv (arg)) != 0;
}

static void Host_SV_God_f (void)
{
	client_t *client;
	int i, value_arg;
	qboolean enable, all;

	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("sv_god: no active server\n");
		return;
	}

	all = Cmd_Argc () > 1 && !q_strcasecmp (Cmd_Argv (1), "all");
	value_arg = !all && Cmd_Argc () > 2 && !strcmp (Cmd_Argv (1), "#") ? 3 : 2;
	enable = Host_ParseServerCheatValue (value_arg, true);
	if (all)
	{
		for (i = 0; i < svs.maxclients; i++)
		{
			client = &svs.clients[i];
			if (!Host_AdminClientActive (client))
				continue;
			if (enable)
				client->edict->v.flags = (int)client->edict->v.flags | FL_GODMODE;
			else
				client->edict->v.flags = (int)client->edict->v.flags & ~FL_GODMODE;
			Con_Printf ("sv_god: %s %s\n", client->name, enable ? "ON" : "OFF");
		}
		return;
	}

	client = Host_FindClientByCommandArgs (1);
	if (!client)
	{
		Con_Printf ("sv_god: no matching active client\n");
		return;
	}
	if (enable)
		client->edict->v.flags = (int)client->edict->v.flags | FL_GODMODE;
	else
		client->edict->v.flags = (int)client->edict->v.flags & ~FL_GODMODE;
	Con_Printf ("sv_god: %s %s\n", client->name, enable ? "ON" : "OFF");
}

static void Host_SV_Noclip_f (void)
{
	client_t *client;
	int i, value_arg;
	qboolean enable, all;

	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("sv_noclip: no active server\n");
		return;
	}

	all = Cmd_Argc () > 1 && !q_strcasecmp (Cmd_Argv (1), "all");
	value_arg = !all && Cmd_Argc () > 2 && !strcmp (Cmd_Argv (1), "#") ? 3 : 2;
	enable = Host_ParseServerCheatValue (value_arg, true);
	if (all)
	{
		for (i = 0; i < svs.maxclients; i++)
		{
			client = &svs.clients[i];
			if (!Host_AdminClientActive (client))
				continue;
			client->edict->v.movetype = enable ? MOVETYPE_NOCLIP : MOVETYPE_WALK;
			Con_Printf ("sv_noclip: %s %s\n", client->name, enable ? "ON" : "OFF");
		}
		return;
	}

	client = Host_FindClientByCommandArgs (1);
	if (!client)
	{
		Con_Printf ("sv_noclip: no matching active client\n");
		return;
	}
	client->edict->v.movetype = enable ? MOVETYPE_NOCLIP : MOVETYPE_WALK;
	Con_Printf ("sv_noclip: %s %s\n", client->name, enable ? "ON" : "OFF");
}

static void Host_SV_ReconnectGame_f (void)
{
	const char *game, *server;
	double delay, retry_interval, timeout;
	char command[512];
	byte data[1024];
	sizebuf_t msg = {0};
	client_t *saved_host_client;
	int written, failed;

	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("sv_reconnect_game: no active server\n");
		return;
	}
	if (Cmd_Argc () < 3)
	{
		Con_Printf ("sv_reconnect_game <game> <server> [delay] [retry] [timeout]\n");
		return;
	}

	game = Cmd_Argv (1);
	server = Cmd_Argv (2);
	if (!COM_IsSafeGameDirName (game))
	{
		Con_Printf ("sv_reconnect_game: invalid game directory \"%s\"\n", game);
		return;
	}
	if (!COM_IsSafeServerAddress (server))
	{
		Con_Printf ("sv_reconnect_game: invalid server address \"%s\"\n", server);
		return;
	}

	delay = Cmd_Argc () > 3 ? atof (Cmd_Argv (3)) : 8.0;
	retry_interval = Cmd_Argc () > 4 ? atof (Cmd_Argv (4)) : 2.0;
	timeout = Cmd_Argc () > 5 ? atof (Cmd_Argv (5)) : 120.0;
	if (!isfinite (delay) || !isfinite (retry_interval) || !isfinite (timeout))
	{
		Con_Printf ("sv_reconnect_game: timing values must be finite\n");
		return;
	}
	delay = CLAMP (0.0, delay, 60.0);
	retry_interval = CLAMP (0.5, retry_interval, 15.0);
	timeout = CLAMP (delay + retry_interval, timeout, 300.0);

	written = q_snprintf (command, sizeof (command),
		"qs_reconnect_game \"%s\" \"%s\" %.3g %.3g %.3g\n",
		game, server, delay, retry_interval, timeout);
	if (written < 0 || (size_t)written >= sizeof (command))
	{
		Con_Printf ("sv_reconnect_game: command is too long\n");
		return;
	}

	msg.data = data;
	msg.maxsize = sizeof (data);
	MSG_WriteByte (&msg, svc_stufftext);
	MSG_WriteString (&msg, command);
	saved_host_client = host_client;
	failed = NET_SendToAll (&msg, 5.0);
	host_client = saved_host_client;

	Con_Printf ("sv_reconnect_game: sent %s", command);
	if (failed)
		Con_Printf ("sv_reconnect_game: failed to notify %d client(s)\n", failed);
}

static edict_t *FindViewthing (void)
{
	int		 i;
	edict_t *e = NULL;

	PR_SwitchQCVM (&sv.qcvm);
	i = qcvm->num_edicts;

	if (i == qcvm->num_edicts)
	{
		for (i = 0; i < qcvm->num_edicts; i++)
		{
			e = EDICT_NUM (i);
			if (!strcmp (PR_GetString (e->v.classname), "viewthing"))
				break;
		}
	}

	if (i == qcvm->num_edicts)
	{
		for (i = 0; i < qcvm->num_edicts; i++)
		{
			e = EDICT_NUM (i);
			if (!strcmp (PR_GetString (e->v.classname), "info_player_start"))
				break;
		}
	}

	if (i == qcvm->num_edicts)
	{
		e = NULL;
		Con_Printf ("No viewthing on map\n");
	}

	PR_SwitchQCVM (NULL);
	return e;
}

/*
==================
Host_Viewmodel_f
==================
*/
static void Host_Viewmodel_f (void)
{
	edict_t	 *e;
	qmodel_t *m;

	e = FindViewthing ();
	if (!e)
		return;

	if (!*Cmd_Argv (1))
		m = NULL;
	else
	{
		m = Mod_ForName (Cmd_Argv (1), false);
		if (!m)
		{
			Con_Printf ("Can't load %s\n", Cmd_Argv (1));
			return;
		}
	}

	PR_SwitchQCVM (&sv.qcvm);
	e->v.modelindex = m ? SV_Precache_Model (m->name) : 0;
	e->v.model = PR_SetEngineString (sv.model_precache[(int)e->v.modelindex]);
	e->v.frame = 0;
	PR_SwitchQCVM (NULL);
}

/*
==================
Host_Viewframe_f
==================
*/
static void Host_Viewframe_f (void)
{
	edict_t	 *e;
	int		  f;
	qmodel_t *m;

	e = FindViewthing ();
	if (!e)
		return;
	m = cl.model_precache[(int)e->v.modelindex];
	if (m)
	{
		f = atoi (Cmd_Argv (1));
		if (f >= m->numframes)
			f = m->numframes - 1;

		e->v.frame = f;
	}
}

static void PrintFrameName (qmodel_t *m, int frame)
{
	aliashdr_t		  *hdr;
	maliasframedesc_t *pframedesc;

	hdr = (aliashdr_t *)Mod_Extradata (m);
	if (!hdr || m->type != mod_alias)
		return;
	pframedesc = &hdr->frames[frame];

	Con_Printf ("frame %i: %s\n", frame, pframedesc->name);
}

/*
==================
Host_Viewnext_f
==================
*/
static void Host_Viewnext_f (void)
{
	edict_t	 *e;
	qmodel_t *m;

	e = FindViewthing ();
	if (!e)
		return;
	m = cl.model_precache[(int)e->v.modelindex];
	if (m)
	{
		e->v.frame = e->v.frame + 1;
		if (e->v.frame >= m->numframes)
			e->v.frame = m->numframes - 1;

		PrintFrameName (m, e->v.frame);
	}
}

/*
==================
Host_Viewprev_f
==================
*/
static void Host_Viewprev_f (void)
{
	edict_t	 *e;
	qmodel_t *m;

	e = FindViewthing ();
	if (!e)
		return;

	m = cl.model_precache[(int)e->v.modelindex];
	if (m)
	{
		e->v.frame = e->v.frame - 1;
		if (e->v.frame < 0)
			e->v.frame = 0;

		PrintFrameName (m, e->v.frame);
	}
}

/*
===============================================================================

DEMO LOOP CONTROL

===============================================================================
*/

/*
==================
Host_Startdemos_f
==================
*/
static void Host_Startdemos_f (void)
{
	int i, c;

	if (cls.state == ca_dedicated)
		return;

	c = Cmd_Argc () - 1;
	if (c > MAX_DEMOS)
	{
		Con_Printf ("Max %i demos in demoloop\n", MAX_DEMOS);
		c = MAX_DEMOS;
	}
	Con_Printf ("%i demo(s) in loop\n", c);

	for (i = 1; i < c + 1; i++)
		q_strlcpy (cls.demos[i - 1], Cmd_Argv (i), sizeof (cls.demos[0]));

	/* A game switch on the way to a server runs the mod's start-up script. */
	if (CL_AutoReconnectPending ())
		cls.demonum = -1;
	if (!sv.active && cls.demonum != -1 && !cls.demoplayback)
	{
		cls.demonum = 0;
		// VR demos are unsupported; use the native menu startup branch in XR.
		if (!cl_startdemos.value || V_TrackedSessionActive ())
		{ /* QuakeSpasm customization: */
			/* go straight to menu/console, no CL_NextDemo */
			cls.demonum = -1;
			if (cl_startmenu.value)
				Cbuf_InsertText ("menu_main\n");
			return;
		}
		CL_NextDemo ();
	}
	else
	{
		cls.demonum = -1;
	}
}

/*
==================
Host_Demos_f

Return to looping demos
==================
*/
static void Host_Demos_f (void)
{
	if (cls.state == ca_dedicated)
		return;
	if (cls.demonum == -1)
		cls.demonum = 1;
	CL_Disconnect_f ();
	CL_NextDemo ();
}

/*
==================
Host_Stopdemo_f

Return to looping demos
==================
*/
static void Host_Stopdemo_f (void)
{
	if (cls.state == ca_dedicated)
		return;
	if (!cls.demoplayback)
		return;
	CL_StopPlayback ();
	CL_Disconnect ();
}

/*
==================
Host_Resetdemos

Clear looping demo list (called on game change)
==================
*/
void Host_Resetdemos (void)
{
	memset (cls.demos, 0, sizeof (cls.demos));
	cls.demonum = 0;
}

static void Info_ClientPrint_Callback (void *ctx, const char *key, const char *val)
{
	SV_ClientPrintf ("%20s: %s\n", key, val);
}

static void Host_Serverinfo_f (void)
{
	// serverinfo command
	if (cmd_source == src_client)
	{
		Info_Enumerate (svs.serverinfo, Info_ClientPrint_Callback, NULL);
		return;
	}
	if (Cmd_Argc () != 3)
	{
		Con_Printf ("Serverinfo:\n");
		if (cls.state >= ca_connected && cmd_source != src_client)
			Info_Print (cl.serverinfo);
		else
			Info_Print (svs.serverinfo);
	}
	else if (cmd_source == src_command)
	{
		const char *key = Cmd_Argv (1);
		const char *val = Cmd_Argv (2);
		if (*key == '*')
		{
			Con_Printf ("Refusing to set key \"%s\"\n", key);
			return;
		}
		SV_UpdateInfo (0, key, val);
	}
	else
		Con_Printf ("Serverinfo may not be changed here\n");
}

static void Host_Setinfo_f (void)
{
	const char *key = Cmd_Argv (1);
	const char *val = Cmd_Argv (2);

	if (cmd_source == src_client)
	{ // clc_stringcmd version
		if (Cmd_Argc () != 3)
		{
			SV_ClientPrintf ("Your Serverside User Info:\n");
			Info_Enumerate (host_client->userinfo, Info_ClientPrint_Callback, NULL);
		}
		else
		{
			if (*key == '*')
				return; // users may not change * keys (beyond initial connection anyway).
			SV_UpdateInfo ((host_client - svs.clients) + 1, key, val);
		}
	}
	else
	{ // console version
		if (Cmd_Argc () != 3)
		{
			Con_Printf ("User Info:\n");
			Info_Print (cls.userinfo);
		}
		else
		{
			cvar_t *var = Cvar_FindVar (key);
			if (var && var->flags & CVAR_USERINFO)
				Cvar_Set (key, val);
			else if (cls.state == ca_connected && !cls.demoplayback)
			{
				char prospective[CLIENT_USER_INFO_STRING_SIZE];
				char command[2048], reason[160] = "setinfo update could not be admitted";
				q_strlcpy (prospective, cls.userinfo, sizeof (prospective));
				if (!CL_PrepareSetinfo (key, val, prospective, sizeof (prospective),
					command, sizeof (command), reason, sizeof (reason)))
				{
					Con_Warning ("Userinfo unchanged: %s.\n", reason);
					return;
				}
				CL_AppendUserinfoCommand (command);
				CL_CommitUserinfoStore (prospective);
			}
			else
			{
				Info_SetKey (cls.userinfo, sizeof (cls.userinfo), key, val);
			}
		}
	}
}
static void Host_User_f (void)
{
	/*if (sv.active)
	{
		int i;
		if (Cmd_Argc() == 2)
		{
			i = atoi(Cmd_Argv(1));

			if (i >= cl.maxclients)
				return;	//not a valid slot.

			Con_Printf("User %i (%s):\n", i, svs.clients[i].name);
			Info_Print(svs.clients[i].userinfo);
		}
		else
		{
			for (i = 0; i < svs.maxclients; i++)
			{
				if (*svs.clients[i].name)
				{
					Con_Printf("User %i (%s):\n", i, svs.clients[i].name);
					Info_Print(svs.clients[i].userinfo);
				}
			}
		}
	}
	else*/
	if (cls.state == ca_connected)
	{
		int i;
		if (Cmd_Argc () == 2)
		{
			i = atoi (Cmd_Argv (1));

			if (i >= cl.maxclients)
				return; // not a valid slot.

			Con_Printf ("User %i (%s):\n", i, cl.scores[i].name);
			Info_Print (cl.scores[i].userinfo);
		}
		else
		{
			for (i = 0; i < cl.maxclients; i++)
			{
				if (*cl.scores[i].name)
				{
					Con_Printf ("User %i (%s):\n", i, cl.scores[i].name);
					Info_Print (cl.scores[i].userinfo);
				}
			}
		}
	}
}

//=============================================================================

/*
==================
Host_InitCommands
==================
*/
void Host_InitCommands (void)
{
	Cmd_AddCommand ("maps", Host_Maps_f);		// johnfitz
	Cmd_AddCommand ("maps_mod", Host_Maps_f);
	Cmd_AddCommand ("skies", Host_Skies_f);
	Cmd_AddCommand ("mods", Host_Mods_f);		// johnfitz
	Cmd_AddCommand ("games", Host_Mods_f);		// as an alias to "mods" -- S.A. / QuakeSpasm
	Cmd_AddCommand ("mapname", Host_Mapname_f); // johnfitz
	Cmd_AddCommand ("randmap", Host_Randmap_f); // ericw

	Cmd_AddCommand_ClientCommand ("serverinfo", Host_Serverinfo_f); // spike
	Cmd_AddCommand_ClientCommand ("setinfo", Host_Setinfo_f);		// spike
	Cmd_AddCommand ("user", Host_User_f);							// spike

	Cmd_AddCommand_ClientCommand ("status", Host_Status_f);
	Cmd_AddCommand ("quit", Host_Quit_f);
	Cmd_AddCommand_ClientCommand ("god", Host_God_f);
	Cmd_AddCommand_ClientCommand ("notarget", Host_Notarget_f);
	Cmd_AddCommand_ClientCommand ("fly", Host_Fly_f);
	Cmd_AddCommand ("map", Host_Map_f);
	Cmd_AddCommand ("restart", Host_Restart_f);
	Cmd_AddCommand ("changelevel", Host_Changelevel_f);
	Cmd_AddCommand ("connect", Host_Connect_f);
	Cmd_AddCommand ("reconnect", Host_Reconnect_f);
	Cmd_AddCommand_ClientCommand ("name", Host_Name_f);
	Cmd_AddCommand_ClientCommand ("noclip", Host_Noclip_f);
	Cmd_AddCommand_ClientCommand ("setpos", Host_SetPos_f); // QuakeSpasm

	Cmd_AddCommand_ClientCommand ("say", Host_Say_f);
	Cmd_AddCommand_ClientCommand ("say_team", Host_Say_Team_f);
	Cmd_AddCommand_ClientCommand ("tell", Host_Tell_f);
	Cmd_AddCommand_ClientCommand ("color", Host_Color_f);
	Cmd_AddCommand_ClientCommand ("kill", Host_Kill_f);
	Cmd_AddCommand_ClientCommand ("pause", Host_Pause_f);
	Cmd_AddCommand_ClientCommand ("spawn", Host_Spawn_f);
	Cmd_AddCommand_ClientCommand ("begin", Host_Begin_f);
	Cmd_AddCommand_ClientCommand ("enablecsqc", Host_EnableCSQC_f);
	Cmd_AddCommand_ClientCommand ("disablecsqc", Host_DisableCSQC_f);
	Cmd_AddCommand_ClientCommand ("coop_teleport_player", Host_CoopTeleportPlayer_f);
	Cmd_AddCommand_ClientCommand ("coop_teleport_spawn", Host_CoopTeleportSpawn_f);
	Cmd_AddCommand_ClientCommand ("prespawn", Host_PreSpawn_f);
	Cmd_AddCommand_ClientCommand ("kick", Host_Kick_f);
	Cmd_AddCommand_ClientCommand ("ping", Host_Ping_f);
	Cmd_AddCommand ("load", Host_Loadgame_f);
	Cmd_AddCommand ("fastload", Host_Loadgame_f);
	Cmd_AddCommand ("save", Host_Savegame_f);
	Cmd_AddCommand_ClientCommand ("give", Host_Give_f);
	Cmd_AddCommand ("sv_giveall", Host_SV_GiveAll_f);
	Cmd_AddCommand ("sv_givekeys", Host_SV_GiveKeys_f);
	Cmd_AddCommand ("sv_god", Host_SV_God_f);
	Cmd_AddCommand ("sv_noclip", Host_SV_Noclip_f);
	Cmd_AddCommand ("sv_reconnect_game", Host_SV_ReconnectGame_f);

	Cmd_AddCommand ("startdemos", Host_Startdemos_f);
	Cmd_AddCommand ("demos", Host_Demos_f);
	Cmd_AddCommand ("stopdemo", Host_Stopdemo_f);

	Cmd_AddCommand ("viewmodel", Host_Viewmodel_f);
	Cmd_AddCommand ("viewframe", Host_Viewframe_f);
	Cmd_AddCommand ("viewnext", Host_Viewnext_f);
	Cmd_AddCommand ("viewprev", Host_Viewprev_f);

	Cmd_AddCommand ("mcache", Mod_Print);
}
