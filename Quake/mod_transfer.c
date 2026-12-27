/*
 * Mod downloads over the game server's UDP port. See mod_transfer.h.
 *
 * Wire format, little endian, after the connectionless marker (-1):
 *   "qsft", version, operation
 *   HELLO  nonce, padding to MT_HELLO_SIZE so that a reply never amplifies
 *   ACK    nonce, cookie, status, list id, list size, total bytes, files, game,
 *          engine version; more may follow in later versions
 *   GET    cookie, list id (first 8 bytes), session, request number,
 *          count, then count of {file, first block, blocks}
 *   DATA   session, request number, file, block, length, CRC-32, bytes
 *   ERROR  session, code
 *   BYE    cookie, list id, session
 * The client pulls: it decides how much is outstanding, resends what got lost
 * and slows down when the line starts to queue, so games on it stay playable.
 * The cookie ties requests to the address that said HELLO.
 */
#include "quakedef.h"
#include "net_sys.h"
#include "net_defs.h"
#include "mod_transfer.h"
#include "dir_util.h"
#include "sha256.h"
#include "miniz.h"
#include "q_ctype.h"

#include <stdlib.h>
#include <string.h>

#ifdef USE_SDL3
typedef SDL_AtomicInt mt_atomic_t;
#define MT_AtomicGet SDL_GetAtomicInt
#define MT_AtomicSet SDL_SetAtomicInt
#define MT_LowPriority() SDL_SetCurrentThreadPriority (SDL_THREAD_PRIORITY_LOW)
#define MT_WaitSemaphore(sem, ms) SDL_WaitSemaphoreTimeout (sem, ms)
#else
typedef SDL_atomic_t mt_atomic_t;
#define MT_AtomicGet SDL_AtomicGet
#define MT_AtomicSet SDL_AtomicSet
#define MT_LowPriority() SDL_SetThreadPriority (SDL_THREAD_PRIORITY_LOW)
#define MT_WaitSemaphore(sem, ms) SDL_SemWaitTimeout (sem, ms)
#endif

#define MT_VERSION		  1
#define MT_HEADER		  10
#define MT_HELLO_SIZE	  1200
#define MT_BLOCK		  1200
#define MT_DATA_HEADER	  (MT_HEADER + 4 + 2 + 4 + 4 + 2 + 4)
#define MT_PACKET		  (MT_DATA_HEADER + MT_BLOCK)
#define MT_LIST_FILE	  0xffffffffu /* the file list itself */
#define MT_PRINT		  16
#define MT_MAX_FILES	  20000
#define MT_MAX_PATH		  200
#define MT_MAX_DEPTH	  8
#define MT_MAX_LIST		  (MT_MAX_FILES * (8 + MT_PRINT + 1 + MT_MAX_PATH))
#define MT_MAX_TOTAL	  ((uint64_t)32 << 30)
#define MT_RANGE_BLOCKS	  64
#define MT_REQUEST_RANGES 24

enum { MT_HELLO = 1, MT_ACK, MT_GET, MT_DATA, MT_ERR, MT_BYE };
enum { MT_STATUS_OFF, MT_STATUS_READY, MT_STATUS_PREPARING, MT_STATUS_NOTHING };
enum { MT_ERR_BUSY = 1, MT_ERR_CHANGED, MT_ERR_COOKIE, MT_ERR_STOPPED };

#ifdef _WIN32
extern int __cdecl rand_s (unsigned int *value);
#endif

cvar_t sv_allowdownload = {"sv_allowdownload", "1", CVAR_ARCHIVE};
cvar_t sv_downloadrate = {"sv_downloadrate", "4096", CVAR_ARCHIVE};
cvar_t cl_allowdownload = {"cl_allowdownload", "1", CVAR_ARCHIVE};

#define MT_DOWNLOAD_FOLDER ".qsvr-downloads"
#define MT_COPIES_FOLDER   ".qsvr-server-mods"
#define MT_COMPLETE_FILE   ".complete"
#define MT_PRINTS_FILE	   ".qsvr-fingerprints"
#define MT_COPIES_KEPT	   4

//============================================================================
// packets

static byte *MT_Put16 (byte *p, unsigned int v)
{
	p[0] = (byte)v;
	p[1] = (byte)(v >> 8);
	return p + 2;
}

static byte *MT_Put32 (byte *p, uint32_t v)
{
	return MT_Put16 (MT_Put16 (p, v & 0xffff), v >> 16);
}

static byte *MT_Put64 (byte *p, uint64_t v)
{
	return MT_Put32 (MT_Put32 (p, (uint32_t)v), (uint32_t)(v >> 32));
}

static uint32_t MT_Get16 (const byte *p)
{
	return p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t MT_Get32 (const byte *p)
{
	return MT_Get16 (p) | (MT_Get16 (p + 2) << 16);
}

static uint64_t MT_Get64 (const byte *p)
{
	return MT_Get32 (p) | ((uint64_t)MT_Get32 (p + 4) << 32);
}

static byte *MT_PutHeader (byte *p, int operation)
{
	memcpy (p, "\xff\xff\xff\xffqsft", 8);
	p[8] = MT_VERSION;
	p[9] = (byte)operation;
	return p + MT_HEADER;
}

static qboolean MT_IsPacket (const byte *data, size_t length)
{
	return length >= MT_HEADER && !memcmp (data, "\xff\xff\xff\xffqsft", 8);
}

static uint32_t MT_DataCRC (const byte *packet, int length)
{
	mz_ulong crc = mz_crc32 (MZ_CRC32_INIT, packet + MT_HEADER, MT_DATA_HEADER - MT_HEADER - 4);
	return (uint32_t)mz_crc32 (crc, packet + MT_DATA_HEADER, length);
}

static socklen_t MT_AddressSize (const struct qsockaddr *address)
{
	return address->qsa_family == AF_INET6 ? sizeof (struct sockaddr_in6) : sizeof (struct sockaddr_in);
}

/* Only what identifies the peer: padding and flow labels may vary. */
static size_t MT_AddressKey (const struct qsockaddr *address, byte key[20], qboolean with_port)
{
	memset (key, 0, 20);
	if (address->qsa_family == AF_INET6)
	{
		const struct sockaddr_in6 *in = (const struct sockaddr_in6 *)address;
		key[0] = 6;
		if (with_port)
			memcpy (key + 2, &in->sin6_port, 2);
		memcpy (key + 4, &in->sin6_addr, 16);
	}
	else
	{
		const struct sockaddr_in *in = (const struct sockaddr_in *)address;
		key[0] = 4;
		if (with_port)
			memcpy (key + 2, &in->sin_port, 2);
		memcpy (key + 4, &in->sin_addr, 4);
	}
	return 20;
}

static void MT_Random (byte *out, size_t size)
{
	static uint32_t counter;
	qs_sha256_t sha;
	byte		digest[32];
	double		now = Sys_DoubleTime ();
	uint64_t	ticks = SDL_GetPerformanceCounter ();
	void	   *stack = &sha;

	memset (digest, 0, sizeof (digest));
#ifdef _WIN32
	{
		for (int i = 0; i < 8; ++i)
		{
			unsigned int word = 0;
			rand_s (&word);
			memcpy (digest + i * 4, &word, 4);
		}
	}
#else
	{
		FILE *source = fopen ("/dev/urandom", "rb");
		if (source)
		{
			if (fread (digest, 1, sizeof (digest), source) != sizeof (digest))
				digest[0] ^= 1;
			fclose (source);
		}
	}
#endif
	++counter;
	QS_SHA256Init (&sha);
	QS_SHA256Update (&sha, digest, sizeof (digest));
	QS_SHA256Update (&sha, &now, sizeof (now));
	QS_SHA256Update (&sha, &ticks, sizeof (ticks));
	QS_SHA256Update (&sha, &stack, sizeof (stack));
	QS_SHA256Update (&sha, &counter, sizeof (counter));
	QS_SHA256Final (&sha, digest);
	memcpy (out, digest, q_min (size, sizeof (digest)));
}

//============================================================================
// which files take part

/* Game data that is sold separately; never offered to anyone. */
static qboolean MT_IsOfficialGame (const char *game)
{
	static const char *const official[] = {
		"id1", "hipnotic", "rogue", "dopa", "mg1", "mg3", "ctf", "q64", "quake64", "rerelease", COM_MODS_FOLDER};
	for (size_t i = 0; i < countof (official); ++i)
		if (!q_strcasecmp (game, official[i]))
			return true;
	return false;
}

static qboolean MT_IsSafeGame (const char *game)
{
	return COM_IsSafeGameDirName (game) && game[0] != '.' && game[0] != '-' &&
		Dir_IsSafeRelativePath (game);
}

static const char *MT_Extension (const char *path)
{
	const char *slash = strrchr (path, '/');
	const char *dot = strrchr (slash ? slash : path, '.');
	return dot ? dot + 1 : "";
}

static qboolean MT_InList (const char *name, const char *const *list, size_t count)
{
	for (size_t i = 0; i < count; ++i)
		if (!q_strcasecmp (name, list[i]))
			return true;
	return false;
}

/* Quake data only, from either side's point of view. Programs, libraries,
 * personal settings, saves, demos, logs and screenshots never take part. */
static qboolean MT_PathAllowed (const char *path)
{
	static const char *const data[] = {
		"pak", "dat", "bsp", "ent", "lit", "vis", "loc", "nav", "way", "mdl", "md3", "md5mesh", "md5anim",
		"spr", "spr32", "lmp", "wad", "wav", "ogg", "mp3", "flac", "opus", "mod", "xm", "it", "s3m", "umx",
		"skin", "shader", "rc", "cfg"};
	/* Player-made files with these types also land in a mod's top folder. */
	static const char *const nested[] = {"tga", "png", "jpg", "jpeg", "pcx", "dds", "txt", "json", "fgd"};
	static const char *const personal[] = {CONFIG_NAME, "config.cfg", "autoexec.cfg", "quakespasm.cfg", "ironwail.cfg"};
	static const char *const folders[] = {"screenshots", "saves", "autosave", "demos", "backups"};
	const char *extension = MT_Extension (path), *name = strrchr (path, '/');
	char		folder[32];
	size_t		length = strcspn (path, "/");

	if (strlen (path) > MT_MAX_PATH || path[0] == '.' || strstr (path, "/.") || !Dir_IsSafeRelativePath (path))
		return false;
	name = name ? name + 1 : path;
	if (path[length] && length < sizeof (folder))
	{
		memcpy (folder, path, length);
		folder[length] = 0;
		if (MT_InList (folder, folders, countof (folders)))
			return false;
	}
	if (MT_InList (name, personal, countof (personal)))
		return false;
	if (MT_InList (extension, data, countof (data)))
		return true;
	return MT_InList (extension, nested, countof (nested)) && (path[length] || !q_strcasecmp (name, "mapdb.json"));
}

/* A difference here can break play on the server. A changed texture, config or
 * server-side progs.dat cannot. */
static qboolean MT_PathMatters (const char *path)
{
	static const char *const types[] = {"pak", "bsp", "mdl", "md3", "md5mesh", "md5anim", "spr", "wav", "ogg"};
	return MT_InList (MT_Extension (path), types, countof (types)) || !q_strcasecmp (path, "csprogs.dat");
}

typedef struct
{
	char	*path; /* relative to the mod folder */
	char	*full; /* where it is on this machine, NULL for a received list */
	uint64_t size;
	int64_t	 mtime;
	int		 order;
	byte	 print[MT_PRINT];
	qboolean printed;
} mt_file_t;

typedef struct
{
	mt_file_t *files;
	int		   count, capacity;
} mt_list_t;

static char *MT_CopyString (const char *text)
{
	const size_t size = strlen (text) + 1;
	char		*copy = (char *)malloc (size);
	if (copy)
		memcpy (copy, text, size);
	return copy;
}

static void MT_FreeList (mt_list_t *list)
{
	for (int i = 0; i < list->count; ++i)
	{
		free (list->files[i].path);
		free (list->files[i].full);
	}
	free (list->files);
	memset (list, 0, sizeof (*list));
}

static mt_file_t *MT_AddFile (mt_list_t *list, const char *path, const char *full)
{
	mt_file_t *file;
	if (list->count >= MT_MAX_FILES)
		return NULL;
	if (list->count == list->capacity)
	{
		const int  capacity = list->capacity ? list->capacity * 2 : 256;
		mt_file_t *files = (mt_file_t *)realloc (list->files, capacity * sizeof (*files));
		if (!files)
			return NULL;
		list->files = files;
		list->capacity = capacity;
	}
	file = &list->files[list->count];
	memset (file, 0, sizeof (*file));
	file->path = MT_CopyString (path);
	file->full = full ? MT_CopyString (full) : NULL;
	file->order = list->count;
	if (!file->path || (full && !file->full))
	{
		free (file->path);
		free (file->full);
		return NULL;
	}
	++list->count;
	return file;
}

static int MT_CompareFiles (const void *a, const void *b)
{
	const mt_file_t *left = (const mt_file_t *)a, *right = (const mt_file_t *)b;
	const int		 names = q_strcasecmp (left->path, right->path);
	return names ? names : left->order - right->order;
}

/* Sort by name; of files whose names differ only in case, the first added wins. */
static void MT_SortList (mt_list_t *list)
{
	int kept = 0;
	if (!list->count)
		return;
	qsort (list->files, list->count, sizeof (*list->files), MT_CompareFiles);
	for (int i = 0; i < list->count; ++i)
	{
		if (kept && !q_strcasecmp (list->files[kept - 1].path, list->files[i].path))
		{
			free (list->files[i].path);
			free (list->files[i].full);
			continue;
		}
		list->files[kept++] = list->files[i];
	}
	list->count = kept;
}

static mt_file_t *MT_FindFile (const mt_list_t *list, const char *path)
{
	int low = 0, high = list->count - 1;
	while (low <= high)
	{
		const int middle = (low + high) / 2;
		const int order = q_strcasecmp (path, list->files[middle].path);
		if (!order)
			return &list->files[middle];
		if (order < 0)
			high = middle - 1;
		else
			low = middle + 1;
	}
	return NULL;
}

typedef struct
{
	mt_list_t	*list;
	const char	*prefix;
	int			 depth;
	mt_atomic_t *stop;
} mt_walk_t;

static qboolean MT_WalkEntry (const char *name, const char *path, qboolean directory, void *context)
{
	mt_walk_t *walk = (mt_walk_t *)context;
	char	   relative[MT_MAX_PATH + 1];
	uint64_t   size;
	int64_t	   mtime;
	mt_file_t *file;

	if (walk->stop && MT_AtomicGet (walk->stop))
		return false;
	if (name[0] == '.' ||
		(size_t)q_snprintf (relative, sizeof (relative), "%s%s", walk->prefix, name) >= sizeof (relative))
		return true;
	/* A link to a folder is reported as a file. */
	if (directory || Sys_FileType (path) == FS_ENT_DIRECTORY)
	{
		mt_walk_t child = *walk;
		if (++child.depth > MT_MAX_DEPTH || (size_t)q_strlcat (relative, "/", sizeof (relative)) >= sizeof (relative))
			return true;
		child.prefix = relative;
		Dir_Visit (path, MT_WalkEntry, &child);
		return !(walk->stop && MT_AtomicGet (walk->stop));
	}
	if (!MT_PathAllowed (relative) || !Dir_FileInfo (path, &size, &mtime))
		return true;
	file = MT_AddFile (walk->list, relative, path);
	if (!file)
		return false;
	file->size = size;
	file->mtime = mtime;
	return true;
}

static void MT_ListFolder (mt_list_t *list, const char *folder, mt_atomic_t *stop)
{
	mt_walk_t walk = {list, "", 0, stop};
	if (Sys_FileType (folder) == FS_ENT_DIRECTORY)
		Dir_Visit (folder, MT_WalkEntry, &walk);
}

//============================================================================
// fingerprints: the whole of a small file, samples of a large one

#define MT_PRINT_WHOLE	 (1024 * 1024)
#define MT_PRINT_SAMPLE	 (16 * 1024)
#define MT_PRINT_SAMPLES 64

static qboolean MT_HashFile (const char *path, uint64_t size, byte print[MT_PRINT])
{
	FILE		*file = Sys_fopen (path, "rb");
	byte		*buffer = (byte *)malloc (MT_PRINT_SAMPLE);
	byte		 digest[32], length[8];
	qs_sha256_t	 sha;
	qboolean	 ok = file && buffer;

	QS_SHA256Init (&sha);
	MT_Put64 (length, size);
	QS_SHA256Update (&sha, length, sizeof (length));
	if (ok && size <= MT_PRINT_WHOLE)
	{
		uint64_t left = size;
		while (ok && left)
		{
			const size_t want = (size_t)q_min (left, (uint64_t)MT_PRINT_SAMPLE);
			ok = fread (buffer, 1, want, file) == want;
			QS_SHA256Update (&sha, buffer, ok ? want : 0);
			left -= want;
		}
	}
	else if (ok)
	{
		for (int i = 0; ok && i < MT_PRINT_SAMPLES; ++i)
		{
			const uint64_t offset = (size - MT_PRINT_SAMPLE) / (MT_PRINT_SAMPLES - 1) * i;
			const uint64_t at = i == MT_PRINT_SAMPLES - 1 ? size - MT_PRINT_SAMPLE : offset;
			ok = !Sys_fseek (file, (qfileofs_t)at, SEEK_SET) &&
				fread (buffer, 1, MT_PRINT_SAMPLE, file) == MT_PRINT_SAMPLE;
			QS_SHA256Update (&sha, buffer, ok ? MT_PRINT_SAMPLE : 0);
		}
	}
	if (file)
		fclose (file);
	free (buffer);
	if (!ok)
		return false;
	QS_SHA256Final (&sha, digest);
	memcpy (print, digest, MT_PRINT);
	return true;
}

/* Remembered between runs so that a large mod is read once, not on every join. */
typedef struct mt_known_s
{
	struct mt_known_s *next;
	uint64_t		   size;
	int64_t			   mtime;
	byte			   print[MT_PRINT];
	char			   path[1];
} mt_known_t;

#define MT_KNOWN_BUCKETS 4096
#define MT_KNOWN_LIMIT	 50000

static SDL_Mutex  *mt_known_mutex;
static mt_known_t *mt_known[MT_KNOWN_BUCKETS];
static int		   mt_known_count;
static qboolean	   mt_known_loaded, mt_known_changed;
static char		   mt_known_file[MAX_OSPATH];

static unsigned int MT_HashPath (const char *path)
{
	unsigned int hash = 2166136261u;
	for (; *path; ++path)
		hash = (hash ^ (byte)*path) * 16777619u;
	return hash % MT_KNOWN_BUCKETS;
}

static void MT_Remember (const char *path, uint64_t size, int64_t mtime, const byte print[MT_PRINT])
{
	const unsigned int bucket = MT_HashPath (path);
	mt_known_t		  *known;

	for (known = mt_known[bucket]; known; known = known->next)
		if (!strcmp (known->path, path))
			break;
	if (!known)
	{
		const size_t length = strlen (path);
		if (mt_known_count >= MT_KNOWN_LIMIT)
			return;
		known = (mt_known_t *)malloc (sizeof (*known) + length);
		if (!known)
			return;
		memcpy (known->path, path, length + 1);
		known->next = mt_known[bucket];
		mt_known[bucket] = known;
		++mt_known_count;
	}
	known->size = size;
	known->mtime = mtime;
	memcpy (known->print, print, MT_PRINT);
	mt_known_changed = true;
}

static void MT_ToHex (const byte *data, size_t size, char *out)
{
	static const char digits[] = "0123456789abcdef";
	for (size_t i = 0; i < size; ++i)
	{
		*out++ = digits[data[i] >> 4];
		*out++ = digits[data[i] & 15];
	}
	*out = 0;
}

static qboolean MT_FromHex (const char *text, byte *out, size_t size)
{
	for (size_t i = 0; i < size; ++i)
	{
		unsigned int value;
		if (!q_isxdigit (text[i * 2]) || !q_isxdigit (text[i * 2 + 1]) || sscanf (text + i * 2, "%2x", &value) != 1)
			return false;
		out[i] = (byte)value;
	}
	return true;
}

static void MT_LoadKnown (void)
{
	char  line[MAX_OSPATH + 128];
	FILE *file;

	if (mt_known_loaded || !mt_known_file[0])
		return;
	mt_known_loaded = true;
	file = Sys_fopen (mt_known_file, "rb");
	if (!file)
		return;
	while (fgets (line, sizeof (line), file))
	{
		byte			   print[MT_PRINT];
		unsigned long long size;
		long long		   mtime;
		int				   used = 0;
		line[strcspn (line, "\r\n")] = 0;
		if (strlen (line) > MT_PRINT * 2 && MT_FromHex (line, print, MT_PRINT) &&
			sscanf (line + MT_PRINT * 2, " %llu %lld %n", &size, &mtime, &used) == 2 && used && line[MT_PRINT * 2 + used])
			MT_Remember (line + MT_PRINT * 2 + used, size, mtime, print);
	}
	fclose (file);
	mt_known_changed = false;
}

static void MT_SaveKnown (void)
{
	char  temporary[MAX_OSPATH], hex[MT_PRINT * 2 + 1];
	FILE *file;

	SDL_LockMutex (mt_known_mutex);
	if (mt_known_changed && mt_known_file[0] &&
		(size_t)q_snprintf (temporary, sizeof (temporary), "%s.tmp", mt_known_file) < sizeof (temporary) &&
		(file = Sys_fopen (temporary, "wb")) != NULL)
	{
		qboolean ok = true;
		for (int i = 0; i < MT_KNOWN_BUCKETS; ++i)
			for (const mt_known_t *known = mt_known[i]; known; known = known->next)
			{
				MT_ToHex (known->print, MT_PRINT, hex);
				if (!strpbrk (known->path, "\r\n") &&
					fprintf (file, "%s %llu %lld %s\n", hex, (unsigned long long)known->size, (long long)known->mtime, known->path) < 0)
					ok = false;
			}
		if (fclose (file))
			ok = false;
		if (!ok || Sys_rename (temporary, mt_known_file))
			Sys_remove (temporary);
		mt_known_changed = false;
	}
	SDL_UnlockMutex (mt_known_mutex);
}

static qboolean MT_FingerprintFile (mt_file_t *file)
{
	const mt_known_t *known;
	qboolean		  found = false;

	if (file->printed)
		return true;
	SDL_LockMutex (mt_known_mutex);
	MT_LoadKnown ();
	for (known = mt_known[MT_HashPath (file->full)]; known; known = known->next)
		if (!strcmp (known->path, file->full))
			break;
	if (known && known->size == file->size && known->mtime == file->mtime)
	{
		memcpy (file->print, known->print, MT_PRINT);
		found = true;
	}
	SDL_UnlockMutex (mt_known_mutex);
	if (!found)
	{
		if (!MT_HashFile (file->full, file->size, file->print))
			return false;
		SDL_LockMutex (mt_known_mutex);
		MT_Remember (file->full, file->size, file->mtime, file->print);
		SDL_UnlockMutex (mt_known_mutex);
	}
	file->printed = true;
	return true;
}

//============================================================================
// the file list as sent

static byte *MT_WriteList (const mt_list_t *list, size_t *size)
{
	size_t total = 8;
	byte  *data, *p;

	for (int i = 0; i < list->count; ++i)
		total += 8 + MT_PRINT + 1 + strlen (list->files[i].path);
	data = p = (byte *)malloc (total);
	if (!data)
		return NULL;
	memcpy (p, "QSF1", 4);
	p = MT_Put32 (p + 4, list->count);
	for (int i = 0; i < list->count; ++i)
	{
		const mt_file_t *file = &list->files[i];
		const size_t	 length = strlen (file->path);
		p = MT_Put64 (p, file->size);
		memcpy (p, file->print, MT_PRINT);
		p += MT_PRINT;
		*p++ = (byte)length;
		memcpy (p, file->path, length);
		p += length;
	}
	*size = total;
	return data;
}

/* The sender is not trusted: any unexpected name rejects the whole list. */
static qboolean MT_ReadList (const byte *data, size_t size, mt_list_t *list)
{
	const byte *p = data + 8, *end = data + size;
	uint32_t	count;
	uint64_t	total = 0;

	memset (list, 0, sizeof (*list));
	if (size < 8 || memcmp (data, "QSF1", 4) || (count = MT_Get32 (data + 4)) > MT_MAX_FILES)
		return false;
	for (uint32_t i = 0; i < count; ++i)
	{
		char	   path[MT_MAX_PATH + 1];
		size_t	   length;
		mt_file_t *file;
		if (end - p < 8 + MT_PRINT + 1)
			goto bad;
		length = p[8 + MT_PRINT];
		if (!length || length > MT_MAX_PATH || (size_t)(end - p) < 8 + MT_PRINT + 1 + length)
			goto bad;
		memcpy (path, p + 8 + MT_PRINT + 1, length);
		path[length] = 0;
		if (strlen (path) != length || !MT_PathAllowed (path) ||
			(i && q_strcasecmp (list->files[i - 1].path, path) >= 0))
			goto bad;
		file = MT_AddFile (list, path, NULL);
		if (!file)
			goto bad;
		file->size = MT_Get64 (p);
		memcpy (file->print, p + 8, MT_PRINT);
		file->printed = true;
		if (file->size > MT_MAX_TOTAL || (total += file->size) > MT_MAX_TOTAL)
			goto bad;
		p += 8 + MT_PRINT + 1 + length;
	}
	if (p == end)
		return true;
bad:
	MT_FreeList (list);
	return false;
}

//============================================================================
// server

#define MT_QUEUE		  256
#define MT_SESSIONS		  24
#define MT_DOWNLOADS	  8 /* of these, how many may fetch files at a time */
#define MT_SESSIONS_PER_IP 6
#define MT_SESSION_RANGES 256
#define MT_SESSION_IDLE	  10.0
#define MT_READ_BLOCKS	  48
#define MT_COOKIE_SECONDS 3600.0

typedef struct
{
	sys_socket_t	 socket;
	unsigned int	 generation;
	struct qsockaddr address;
	int				 length;
	byte			 data[MT_HELLO_SIZE];
} mt_inbound_t;

typedef struct
{
	char game[MAX_QPATH];
	char roots[MAX_BASEDIRS][MAX_OSPATH]; /* strongest first */
	int	 num_roots;
} mt_source_t;

typedef struct
{
	uint32_t file, block;
	uint16_t count, request;
} mt_range_t;

typedef struct
{
	qboolean		 used, downloading;
	uint32_t		 id;
	struct qsockaddr address;
	byte			 key[20];
	sys_socket_t	 socket;
	unsigned int	 generation;
	double			 last_active;
	mt_range_t		 ranges[MT_SESSION_RANGES];
	int				 first, count;
	FILE			*open;
	uint32_t		 open_file;
	uint32_t		 cached_block;
	size_t			 cached_bytes;
	byte			 cache[MT_READ_BLOCKS * MT_BLOCK];
} mt_session_t;

/* Shared with the main thread, guarded by mutex. */
static struct
{
	SDL_Mutex	  *mutex, *send_mutex;
	SDL_Semaphore *wake;
	SDL_Thread	  *thread;
	mt_atomic_t	   quit;
	mt_inbound_t  *queue;
	int			   first, count;
	qboolean	   active, allowed;
	double		   rate;
	mt_source_t	   source;
	unsigned int   source_serial, scan_serial;
	unsigned int   generation; /* guarded by send_mutex */
} mt_server;

/* Owned by the worker. */
typedef struct
{
	mt_source_t	  source;
	unsigned int  source_serial, scan_serial, scanned_serial;
	qboolean	  active, allowed, ready, building, failed;
	double		  rate, tokens, token_time;
	mt_list_t	  list, next;
	int			  next_file;
	byte		 *data;
	size_t		  data_size;
	uint64_t	  total;
	byte		  id[32];
	byte		  secret[32];
	mt_session_t *sessions;
	int			  turn;
} mt_worker_t;

static uint64_t MT_Cookie (const mt_worker_t *worker, const struct qsockaddr *address, double time)
{
	qs_sha256_t sha;
	byte		digest[32], key[20], epoch[8];
	MT_Put64 (epoch, (uint64_t)(time / MT_COOKIE_SECONDS));
	QS_SHA256Init (&sha);
	QS_SHA256Update (&sha, worker->secret, sizeof (worker->secret));
	QS_SHA256Update (&sha, key, MT_AddressKey (address, key, true));
	QS_SHA256Update (&sha, epoch, sizeof (epoch));
	QS_SHA256Final (&sha, digest);
	return MT_Get64 (digest);
}

static qboolean MT_CookieValid (const mt_worker_t *worker, const struct qsockaddr *address, uint64_t cookie)
{
	const double now = Sys_DoubleTime ();
	return cookie == MT_Cookie (worker, address, now) ||
		(now >= MT_COOKIE_SECONDS && cookie == MT_Cookie (worker, address, now - MT_COOKIE_SECONDS));
}

/* False only when the socket cannot take more right now. */
static qboolean MT_ServerSend (sys_socket_t socket, unsigned int generation, const struct qsockaddr *address, const byte *data, int length)
{
	qboolean sent = true;
	SDL_LockMutex (mt_server.send_mutex);
	if (generation == mt_server.generation &&
		sendto (socket, (const char *)data, length, 0, (const struct sockaddr *)address, MT_AddressSize (address)) < 0 &&
		SOCKETERRNO == NET_EWOULDBLOCK)
		sent = false;
	SDL_UnlockMutex (mt_server.send_mutex);
	return sent;
}

static void MT_ServerError (const mt_inbound_t *packet, uint32_t session, int code)
{
	byte reply[MT_HEADER + 5], *p = MT_PutHeader (reply, MT_ERR);
	p = MT_Put32 (p, session);
	*p++ = (byte)code;
	MT_ServerSend (packet->socket, packet->generation, &packet->address, reply, (int)(p - reply));
}

static void MT_CloseSession (mt_session_t *session)
{
	if (session->open)
		fclose (session->open);
	session->open = NULL;
	session->used = false;
	session->count = 0;
}

static void MT_CloseSessions (mt_worker_t *worker)
{
	for (int i = 0; i < MT_SESSIONS; ++i)
		MT_CloseSession (&worker->sessions[i]);
}

static void MT_DropServerList (mt_worker_t *worker)
{
	MT_CloseSessions (worker);
	MT_FreeList (&worker->list);
	free (worker->data);
	worker->data = NULL;
	worker->ready = false;
}

/* Other configs in the top folder may hold the operator's own settings and
 * passwords. Share only those the mod itself runs. */
static void MT_KeepModConfigs (mt_list_t *list)
{
	static const char *const startup[] = {"quake.rc", "default.cfg"};
	char *scripts = (char *)calloc (2, 65537);
	int	  kept = 0;

	for (size_t i = 0; scripts && i < countof (startup); ++i)
	{
		const mt_file_t *file = MT_FindFile (list, startup[i]);
		FILE			*in = file ? Sys_fopen (file->full, "rb") : NULL;
		if (in)
		{
			char *text = scripts + i * 65537;
			size_t length = fread (text, 1, 65536, in);
			for (size_t c = 0; c < length; ++c)
				text[c] = text[c] ? (char)q_tolower (text[c]) : ' ';
			fclose (in);
		}
	}
	for (int i = 0; i < list->count; ++i)
	{
		mt_file_t *file = &list->files[i];
		qboolean   keep = q_strcasecmp (MT_Extension (file->path), "cfg") || strchr (file->path, '/') ||
			!q_strcasecmp (file->path, startup[1]);
		if (!keep && scripts)
		{
			char needle[MT_MAX_PATH + 8];
			q_snprintf (needle, sizeof (needle), "exec %s", file->path);
			for (char *c = needle; *c; ++c)
				*c = (char)q_tolower (*c);
			keep = strstr (scripts, needle) || strstr (scripts + 65537, needle);
		}
		if (keep)
			list->files[kept++] = *file;
		else
		{
			free (file->path);
			free (file->full);
		}
	}
	list->count = kept;
	free (scripts);
}

static void MT_StartScan (mt_worker_t *worker)
{
	char folder[MAX_OSPATH];
	MT_FreeList (&worker->next);
	for (int i = 0; i < worker->source.num_roots; ++i)
		if ((size_t)q_snprintf (folder, sizeof (folder), "%s/%s", worker->source.roots[i], worker->source.game) < sizeof (folder))
			MT_ListFolder (&worker->next, folder, &mt_server.quit);
	MT_SortList (&worker->next);
	MT_KeepModConfigs (&worker->next);
	worker->next_file = 0;
	worker->building = true;
	worker->scanned_serial = worker->scan_serial;
}

static void MT_FinishScan (mt_worker_t *worker)
{
	size_t		size = 0;
	byte	   *data = worker->next.count ? MT_WriteList (&worker->next, &size) : NULL;
	byte		id[32];
	qs_sha256_t sha;

	worker->building = false;
	worker->failed = !data;
	MT_SaveKnown ();
	if (!data)
	{
		MT_FreeList (&worker->next);
		MT_DropServerList (worker);
		return;
	}
	QS_SHA256Init (&sha);
	QS_SHA256Update (&sha, data, size);
	QS_SHA256Final (&sha, id);
	if (worker->ready && !memcmp (id, worker->id, sizeof (id)))
	{
		/* Nothing changed; downloads in progress carry on. */
		for (int i = 0; i < worker->list.count; ++i)
			worker->list.files[i].mtime = worker->next.files[i].mtime;
		MT_FreeList (&worker->next);
		free (data);
		return;
	}
	MT_DropServerList (worker);
	worker->list = worker->next;
	memset (&worker->next, 0, sizeof (worker->next));
	worker->data = data;
	worker->data_size = size;
	worker->total = 0;
	for (int i = 0; i < worker->list.count; ++i)
		worker->total += worker->list.files[i].size;
	memcpy (worker->id, id, sizeof (id));
	worker->ready = true;
}

/* One file per call, so that waiting clients keep getting answers. */
static void MT_ScanStep (mt_worker_t *worker)
{
	if (worker->next_file < worker->next.count)
	{
		mt_file_t *file = &worker->next.files[worker->next_file];
		if (MT_FingerprintFile (file))
			++worker->next_file;
		else
		{
			/* Unreadable: leave it out rather than failing every download. */
			free (file->path);
			free (file->full);
			memmove (file, file + 1, (worker->next.count - worker->next_file - 1) * sizeof (*file));
			--worker->next.count;
		}
		return;
	}
	MT_FinishScan (worker);
}

static void MT_ServerHello (mt_worker_t *worker, const mt_inbound_t *packet)
{
	byte   reply[MT_HELLO_SIZE], *p;
	size_t length = strlen (worker->source.game);
	int	   status = MT_STATUS_NOTHING;

	if (packet->length < MT_HELLO_SIZE)
		return;
	if (!worker->allowed)
		status = MT_STATUS_OFF;
	else if (worker->source.num_roots)
	{
		if (!worker->building && worker->scanned_serial != worker->scan_serial)
			MT_StartScan (worker);
		status = worker->building ? MT_STATUS_PREPARING : worker->ready ? MT_STATUS_READY : MT_STATUS_NOTHING;
	}
	p = MT_PutHeader (reply, MT_ACK);
	memcpy (p, packet->data + MT_HEADER, 4);
	p = MT_Put64 (p + 4, MT_Cookie (worker, &packet->address, Sys_DoubleTime ()));
	*p++ = (byte)status;
	memset (p, 0, 32);
	if (status == MT_STATUS_READY)
		memcpy (p, worker->id, 32);
	p = MT_Put32 (p + 32, status == MT_STATUS_READY ? (uint32_t)worker->data_size : 0);
	p = MT_Put64 (p, status == MT_STATUS_READY ? worker->total : 0);
	p = MT_Put32 (p, status == MT_STATUS_READY ? worker->list.count : 0);
	*p++ = (byte)length;
	memcpy (p, worker->source.game, length);
	p += length;
	*p++ = (byte)strlen (QSVR_VERSION);
	memcpy (p, QSVR_VERSION, strlen (QSVR_VERSION));
	p += strlen (QSVR_VERSION);
	MT_ServerSend (packet->socket, packet->generation, &packet->address, reply, (int)(p - reply));
}

static mt_session_t *MT_ServerSession (mt_worker_t *worker, const mt_inbound_t *packet, uint32_t id, qboolean create)
{
	mt_session_t *free_slot = NULL;
	byte		  key[20], host[20];
	int			  same_host = 0;
	const double  now = Sys_DoubleTime ();

	MT_AddressKey (&packet->address, key, true);
	MT_AddressKey (&packet->address, host, false);
	for (int i = 0; i < MT_SESSIONS; ++i)
	{
		mt_session_t *session = &worker->sessions[i];
		byte		  other[20];
		if (session->used && session->id == id && !memcmp (session->key, key, sizeof (key)))
			return session;
		if (session->used && now - session->last_active > MT_SESSION_IDLE)
			MT_CloseSession (session);
		if (!session->used)
		{
			free_slot = session;
			continue;
		}
		MT_AddressKey (&session->address, other, false);
		same_host += !memcmp (other, host, sizeof (host));
	}
	if (!create || !free_slot || same_host >= MT_SESSIONS_PER_IP)
		return NULL;
	free_slot->used = true;
	free_slot->downloading = false;
	free_slot->id = id;
	free_slot->address = packet->address;
	memcpy (free_slot->key, key, sizeof (key));
	free_slot->first = free_slot->count = 0;
	free_slot->open_file = MT_LIST_FILE;
	free_slot->cached_bytes = 0;
	return free_slot;
}

static void MT_ServerRequest (mt_worker_t *worker, const mt_inbound_t *packet, int operation)
{
	const byte	 *p = packet->data + MT_HEADER;
	uint32_t	  id;
	unsigned int  request, count;
	mt_session_t *session;

	if (packet->length < MT_HEADER + 8 + 8 + 4)
		return;
	id = MT_Get32 (p + 16);
	if (!MT_CookieValid (worker, &packet->address, MT_Get64 (p)))
	{
		MT_ServerError (packet, id, MT_ERR_COOKIE);
		return;
	}
	if (operation == MT_BYE)
	{
		session = MT_ServerSession (worker, packet, id, false);
		if (session)
			MT_CloseSession (session);
		return;
	}
	if (packet->length < MT_HEADER + 8 + 8 + 4 + 2 + 1)
		return;
	request = MT_Get16 (p + 20);
	count = p[22];
	if (packet->length != (int)(MT_HEADER + 23 + count * 10))
		return;
	if (!worker->allowed)
	{
		MT_ServerError (packet, id, MT_ERR_STOPPED);
		return;
	}
	if (!worker->ready || memcmp (worker->id, p + 8, 8))
	{
		MT_ServerError (packet, id, MT_ERR_CHANGED);
		return;
	}
	session = MT_ServerSession (worker, packet, id, true);
	if (!session)
	{
		MT_ServerError (packet, id, MT_ERR_BUSY);
		return;
	}
	/* Reading the list is always possible: a player who has the mod must not
	 * wait for other players' downloads. */
	if (!session->downloading && count && MT_Get32 (p + 23) != MT_LIST_FILE)
	{
		int downloads = 0;
		for (int i = 0; i < MT_SESSIONS; ++i)
			downloads += worker->sessions[i].used && worker->sessions[i].downloading;
		if (downloads >= MT_DOWNLOADS)
		{
			MT_ServerError (packet, id, MT_ERR_BUSY);
			return;
		}
		session->downloading = true;
	}
	session->socket = packet->socket;
	session->generation = packet->generation;
	session->last_active = Sys_DoubleTime ();
	for (p += 23; count && session->count < MT_SESSION_RANGES; --count, p += 10)
	{
		mt_range_t *range = &session->ranges[(session->first + session->count) % MT_SESSION_RANGES];
		range->file = MT_Get32 (p);
		range->block = MT_Get32 (p + 4);
		range->count = (uint16_t)q_min (MT_Get16 (p + 8), (uint32_t)MT_RANGE_BLOCKS);
		range->request = (uint16_t)request;
		if (range->count && (range->file == MT_LIST_FILE || range->file < (uint32_t)worker->list.count))
			++session->count;
	}
}

/* Bytes of one block, or 0 past the end, or -1 when the file is not the one
 * that was listed any more. */
static int MT_ServerRead (mt_worker_t *worker, mt_session_t *session, uint32_t file, uint32_t block, const byte **out)
{
	const uint64_t offset = (uint64_t)block * MT_BLOCK;

	if (file == MT_LIST_FILE)
	{
		if (offset >= worker->data_size)
			return 0;
		*out = worker->data + offset;
		return (int)q_min (worker->data_size - (size_t)offset, (size_t)MT_BLOCK);
	}
	if (offset >= worker->list.files[file].size)
		return 0;
	if (!session->open || session->open_file != file)
	{
		const mt_file_t *entry = &worker->list.files[file];
		uint64_t		 size;
		int64_t			 mtime;
		if (session->open)
			fclose (session->open);
		session->open = NULL;
		session->cached_bytes = 0;
		if (!Dir_FileInfo (entry->full, &size, &mtime) || size != entry->size || mtime != entry->mtime ||
			!(session->open = Sys_fopen (entry->full, "rb")))
			return -1;
		session->open_file = file;
	}
	if (!session->cached_bytes || block < session->cached_block ||
		(size_t)(block - session->cached_block) * MT_BLOCK >= session->cached_bytes)
	{
		session->cached_block = block;
		session->cached_bytes = 0;
		if (Sys_fseek (session->open, (qfileofs_t)offset, SEEK_SET))
			return -1;
		session->cached_bytes = fread (session->cache, 1, sizeof (session->cache), session->open);
		if (!session->cached_bytes)
			return -1;
	}
	{
		const size_t start = (size_t)(block - session->cached_block) * MT_BLOCK;
		*out = session->cache + start;
		return (int)q_min (session->cached_bytes - start, (size_t)MT_BLOCK);
	}
}

/* Send one block for the next client in turn. False when there was nothing to
 * send or the socket is full. */
static qboolean MT_ServerSendNext (mt_worker_t *worker)
{
	for (int tried = 0; tried < MT_SESSIONS; ++tried)
	{
		mt_session_t *session = &worker->sessions[worker->turn];
		worker->turn = (worker->turn + 1) % MT_SESSIONS;
		while (session->used && session->count)
		{
			mt_range_t *range = &session->ranges[session->first];
			const byte *data = NULL;
			byte		packet[MT_PACKET], *p;
			const int	length = range->count ? MT_ServerRead (worker, session, range->file, range->block, &data) : 0;

			if (length < 0)
			{
				/* Changed on disk: list everything again for the next request. */
				MT_DropServerList (worker);
				worker->scanned_serial = worker->scan_serial - 1;
				return false;
			}
			if (!length)
			{
				session->first = (session->first + 1) % MT_SESSION_RANGES;
				--session->count;
				continue;
			}
			p = MT_PutHeader (packet, MT_DATA);
			p = MT_Put32 (p, session->id);
			p = MT_Put16 (p, range->request);
			p = MT_Put32 (p, range->file);
			p = MT_Put32 (p, range->block);
			p = MT_Put16 (p, length);
			memcpy (packet + MT_DATA_HEADER, data, length);
			MT_Put32 (p, MT_DataCRC (packet, length));
			if (!MT_ServerSend (session->socket, session->generation, &session->address, packet, MT_DATA_HEADER + length))
			{
				worker->turn = (worker->turn + MT_SESSIONS - 1) % MT_SESSIONS;
				return false;
			}
			worker->tokens -= MT_DATA_HEADER + length;
			++range->block;
			--range->count;
			return true;
		}
	}
	return false;
}

static qboolean MT_ServerHasWork (const mt_worker_t *worker)
{
	for (int i = 0; i < MT_SESSIONS; ++i)
		if (worker->sessions[i].used && worker->sessions[i].count)
			return true;
	return false;
}

/* Take over what the main thread changed, then one packet if there is one. */
static qboolean MT_ServerReceive (mt_worker_t *worker, mt_inbound_t *packet)
{
	qboolean got = false, changed;

	SDL_LockMutex (mt_server.mutex);
	changed = worker->source_serial != mt_server.source_serial || (worker->active && !mt_server.active);
	if (changed)
		worker->source = mt_server.source;
	worker->source_serial = mt_server.source_serial;
	worker->scan_serial = mt_server.scan_serial;
	worker->active = mt_server.active;
	worker->allowed = mt_server.allowed;
	worker->rate = mt_server.rate;
	if (mt_server.count)
	{
		*packet = mt_server.queue[mt_server.first];
		mt_server.first = (mt_server.first + 1) % MT_QUEUE;
		--mt_server.count;
		got = true;
	}
	SDL_UnlockMutex (mt_server.mutex);
	if (changed)
	{
		MT_DropServerList (worker);
		MT_FreeList (&worker->next);
		worker->building = false;
		worker->scanned_serial = worker->scan_serial - 1;
	}
	return got;
}

static int MT_ServerThread (void *unused)
{
	mt_worker_t	 *worker = (mt_worker_t *)calloc (1, sizeof (*worker));
	mt_inbound_t *packet = (mt_inbound_t *)malloc (sizeof (*packet));

	(void)unused;
	if (worker)
		worker->sessions = (mt_session_t *)calloc (MT_SESSIONS, sizeof (*worker->sessions));
	if (!worker || !packet || !worker->sessions)
		goto done;
	MT_LowPriority ();
	MT_Random (worker->secret, sizeof (worker->secret));
	worker->token_time = Sys_DoubleTime ();
	while (!MT_AtomicGet (&mt_server.quit))
	{
		qboolean busy = false;
		double	 now;

		while (MT_ServerReceive (worker, packet))
		{
			const int operation = packet->data[9];
			busy = true;
			if (!worker->active || packet->data[8] != MT_VERSION)
				continue;
			if (operation == MT_HELLO)
				MT_ServerHello (worker, packet);
			else if (operation == MT_GET || operation == MT_BYE)
				MT_ServerRequest (worker, packet, operation);
		}
		if (worker->building)
		{
			MT_ScanStep (worker);
			busy = true;
		}
		now = Sys_DoubleTime ();
		if (worker->rate > 0)
		{
			/* Short bursts keep the game's own packets from waiting. */
			const double burst = q_max (worker->rate * 0.004, 4.0 * MT_PACKET);
			worker->tokens = q_min (worker->tokens + (now - worker->token_time) * worker->rate, burst);
		}
		else
			worker->tokens = 64.0 * MT_PACKET;
		worker->token_time = now;
		while (worker->tokens > 0 && MT_ServerSendNext (worker))
			busy = true;
		if (MT_ServerHasWork (worker))
			SDL_Delay (1);
		else if (!busy)
			MT_WaitSemaphore (mt_server.wake, 1000);
	}
	MT_DropServerList (worker);
	MT_FreeList (&worker->next);
done:
	if (worker)
		free (worker->sessions);
	free (worker);
	free (packet);
	return 0;
}

qboolean ModTransfer_ServerPacket (ptrdiff_t socket, const struct qsockaddr *address, const byte *data, unsigned int length)
{
	if (!MT_IsPacket (data, length))
		return false;
	if (length > MT_HELLO_SIZE || !mt_server.mutex || !mt_server.active ||
		(address->qsa_family != AF_INET && address->qsa_family != AF_INET6))
		return true;
	if (!mt_server.thread)
	{
		MT_AtomicSet (&mt_server.quit, 0);
		mt_server.thread = SDL_CreateThread (MT_ServerThread, "mod downloads", NULL);
		if (!mt_server.thread)
			return true;
	}
	SDL_LockMutex (mt_server.mutex);
	mt_server.allowed = sv_allowdownload.value != 0;
	mt_server.rate = sv_downloadrate.value > 0 ? q_max (sv_downloadrate.value, 16.f) * 1024.0 : 0.0;
	if (mt_server.count < MT_QUEUE)
	{
		mt_inbound_t *packet = &mt_server.queue[(mt_server.first + mt_server.count++) % MT_QUEUE];
		packet->socket = (sys_socket_t)socket;
		packet->generation = mt_server.generation;
		packet->address = *address;
		packet->length = length;
		memcpy (packet->data, data, length);
	}
	SDL_UnlockMutex (mt_server.mutex);
	SDL_SignalSemaphore (mt_server.wake);
	return true;
}

/* Strongest root first, as the engine searches them. */
static void MT_CopyRoots (mt_source_t *source)
{
	source->num_roots = 0;
	for (int i = com_numbasedirs - 1; i >= 0 && source->num_roots < MAX_BASEDIRS; --i)
		q_strlcpy (source->roots[source->num_roots++], com_basedirs[i], MAX_OSPATH);
}

void ModTransfer_ServerStart (void)
{
	mt_source_t source;
	const char *game = COM_GetGameNames (false);

	if (!mt_server.mutex)
		return;
	memset (&source, 0, sizeof (source));
	if (strlen (game) < sizeof (source.game) && MT_IsSafeGame (game))
	{
		q_strlcpy (source.game, game, sizeof (source.game));
		if (!MT_IsOfficialGame (game))
			MT_CopyRoots (&source);
	}
	SDL_LockMutex (mt_server.mutex);
	if (memcmp (&source, &mt_server.source, sizeof (source)))
	{
		mt_server.source = source;
		++mt_server.source_serial;
	}
	++mt_server.scan_serial;
	mt_server.active = true;
	SDL_UnlockMutex (mt_server.mutex);
}

void ModTransfer_ServerStop (void)
{
	if (!mt_server.mutex)
		return;
	SDL_LockMutex (mt_server.mutex);
	mt_server.active = false;
	mt_server.count = 0;
	SDL_UnlockMutex (mt_server.mutex);
	if (mt_server.thread)
		SDL_SignalSemaphore (mt_server.wake);
}

void ModTransfer_ServerForgetSockets (void)
{
	if (!mt_server.mutex)
		return;
	SDL_LockMutex (mt_server.mutex);
	mt_server.count = 0;
	SDL_UnlockMutex (mt_server.mutex);
	SDL_LockMutex (mt_server.send_mutex);
	++mt_server.generation;
	SDL_UnlockMutex (mt_server.send_mutex);
}

//============================================================================
// client

#define MT_WINDOW		 4096
#define MT_ADDRESSES	 4
#define MT_QUEUE_TARGET	 0.025 /* seconds of extra delay a download may add */
#define MT_SILENCE		 6.0
#define MT_RECONTACT	 25.0

static struct
{
	SDL_Mutex		  *mutex;
	SDL_Thread		  *thread;
	mt_atomic_t		   cancel, proceed;
	qboolean		   finished; /* the thread is about to return */
	modtransfer_info_t info;
	char			   server[MAX_OSPATH];
	char			   expected[MAX_QPATH];
	double			   timeout;
	qboolean		   compare;
	char			   write_root[MAX_OSPATH];
	mt_source_t		   source;
} mt_client;

typedef struct
{
	uint32_t file;
	uint64_t size;
	uint32_t first_block; /* earlier blocks are on disk already */
	uint64_t base;		  /* number of the first block in the whole transfer */
	uint64_t blocks;
} mt_unit_t;

typedef struct
{
	byte	 state; /* MT_SLOT_* */
	uint16_t length, request;
	double	 sent;
} mt_slot_t;

enum { MT_SLOT_FREE, MT_SLOT_SENT, MT_SLOT_LOST, MT_SLOT_HAVE };

typedef enum
{
	MT_PULL_DONE,
	MT_PULL_CANCELLED,
	MT_PULL_BUSY,
	MT_PULL_CHANGED,
	MT_PULL_RECONTACT,
	MT_PULL_STOPPED,
	MT_PULL_LOCAL_ERROR
} mt_pull_t;

typedef struct mt_job_s mt_job_t;
typedef qboolean (*mt_sink_t) (mt_job_t *job, int unit, uint64_t offset, const byte *data, int length);

struct mt_job_s
{
	sys_socket_t	 sockets[2];
	struct qsockaddr addresses[MT_ADDRESSES];
	int				 num_addresses;
	sys_socket_t	 socket;
	struct qsockaddr address;
	/* The last ACK. */
	int				 status;
	uint64_t		 cookie;
	byte			 id[32];
	uint32_t		 list_size;
	char			 game[MAX_QPATH];
	char			 version[24];
	/* Pull state kept between calls. */
	uint32_t		 session;
	uint16_t		 request;
	double			 window, rtt, rtt_floor;
	mt_slot_t		*slots;
	byte			*blocks;
	/* The server's files and what to do with them. */
	byte			*list_data;
	mt_list_t		 list;
	mt_unit_t		*units;
	int				 num_units;
	int				*unit_of_file;
	char			 staging[MAX_OSPATH];
	FILE			*part;
	int				 part_unit;
	char			 error[160];
	double			 rate_time;
	uint64_t		 rate_bytes;
};

static qboolean MT_Cancelled (void)
{
	return MT_AtomicGet (&mt_client.cancel) != 0;
}

static void MT_SetState (modtransfer_state_t state, const char *message)
{
	SDL_LockMutex (mt_client.mutex);
	mt_client.info.state = state;
	q_strlcpy (mt_client.info.message, message, sizeof (mt_client.info.message));
	SDL_UnlockMutex (mt_client.mutex);
}

static void MT_CloseSockets (mt_job_t *job)
{
	for (int i = 0; i < 2; ++i)
		if (job->sockets[i] != INVALID_SOCKET)
			closesocket (job->sockets[i]);
	job->sockets[0] = job->sockets[1] = INVALID_SOCKET;
}

static qboolean MT_Resolve (mt_job_t *job, const char *server)
{
	char			 host[MAX_OSPATH], port[16];
	struct addrinfo	 hints, *found = NULL;
	char			*separator;

	q_strlcpy (host, server, sizeof (host));
	q_snprintf (port, sizeof (port), "%d", net_hostport);
	separator = strrchr (host, ':');
	if (host[0] == '[')
	{
		char *close = strchr (host, ']');
		if (!close)
			return false;
		if (close[1] == ':')
			q_strlcpy (port, close + 2, sizeof (port));
		*close = 0;
		memmove (host, host + 1, strlen (host));
	}
	else if (separator && strchr (host, ':') == separator)
	{
		q_strlcpy (port, separator + 1, sizeof (port));
		*separator = 0;
	}
	memset (&hints, 0, sizeof (hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_DGRAM;
	if (getaddrinfo (host, port, &hints, &found))
		return false;
	for (struct addrinfo *entry = found; entry && job->num_addresses < MT_ADDRESSES; entry = entry->ai_next)
	{
		const int slot = entry->ai_family == AF_INET6;
		if ((entry->ai_family != AF_INET && entry->ai_family != AF_INET6) ||
			(size_t)entry->ai_addrlen > sizeof (job->addresses[0]))
			continue;
		if (job->sockets[slot] == INVALID_SOCKET)
		{
			int buffer = 1024 * 1024;
			job->sockets[slot] = socket (entry->ai_family, SOCK_DGRAM, 0);
			if (job->sockets[slot] == INVALID_SOCKET)
				continue;
			setsockopt (job->sockets[slot], SOL_SOCKET, SO_RCVBUF, (const char *)&buffer, sizeof (buffer));
		}
		memset (&job->addresses[job->num_addresses], 0, sizeof (job->addresses[0]));
		memcpy (&job->addresses[job->num_addresses++], entry->ai_addr, entry->ai_addrlen);
	}
	freeaddrinfo (found);
	return job->num_addresses > 0;
}

/* One packet from either socket within the given time. */
static int MT_Receive (mt_job_t *job, byte *data, int size, struct qsockaddr *from, sys_socket_t *socket, double wait)
{
	fd_set		   readable;
	struct timeval timeout;
	sys_socket_t   highest = 0;

	FD_ZERO (&readable);
	for (int i = 0; i < 2; ++i)
		if (job->sockets[i] != INVALID_SOCKET)
		{
			FD_SET (job->sockets[i], &readable);
			highest = q_max (highest, job->sockets[i]);
		}
	timeout.tv_sec = (long)wait;
	timeout.tv_usec = (long)((wait - (double)timeout.tv_sec) * 1000000.0);
	if (selectsocket ((int)highest + 1, &readable, NULL, NULL, &timeout) <= 0)
		return 0;
	for (int i = 0; i < 2; ++i)
	{
		socklen_t length = sizeof (*from);
		int		  got;
		if (job->sockets[i] == INVALID_SOCKET || !FD_ISSET (job->sockets[i], &readable))
			continue;
		memset (from, 0, sizeof (*from));
		got = (int)recvfrom (job->sockets[i], (char *)data, size, 0, (struct sockaddr *)from, &length);
		*socket = job->sockets[i];
		/* An unreachable port shows up as an error here; the caller's own
		 * deadlines decide what silence means. */
		return got > 0 ? got : -1;
	}
	return 0;
}

static void MT_SendTo (sys_socket_t socket, const struct qsockaddr *address, const byte *data, int length)
{
	if (sendto (socket, (const char *)data, length, 0, (const struct sockaddr *)address, MT_AddressSize (address)) < 0)
		SDL_Delay (1);
}

static qboolean MT_SamePeer (const struct qsockaddr *a, const struct qsockaddr *b)
{
	byte left[20], right[20];
	MT_AddressKey (a, left, true);
	MT_AddressKey (b, right, true);
	return !memcmp (left, right, sizeof (left));
}

static qboolean MT_ReadAck (mt_job_t *job, const byte *data, int length, uint32_t nonce)
{
	const byte *p = data + MT_HEADER;
	size_t		name, version;
	const int	fixed = MT_HEADER + 4 + 8 + 1 + 32 + 4 + 8 + 4 + 1;

	if (length < fixed || !MT_IsPacket (data, length) || data[8] != MT_VERSION || data[9] != MT_ACK || MT_Get32 (p) != nonce)
		return false;
	name = data[fixed - 1];
	if (length < fixed + (int)name + 1 || name >= sizeof (job->game))
		return false;
	version = data[fixed + name];
	if (length < fixed + (int)name + 1 + (int)version || version >= sizeof (job->version))
		return false;
	memcpy (job->version, data + fixed + name + 1, version);
	job->version[version] = 0;
	if (strspn (job->version, "0123456789.") != version)
		job->version[0] = 0;
	job->cookie = MT_Get64 (p + 4);
	job->status = p[12];
	memcpy (job->id, p + 13, 32);
	job->list_size = MT_Get32 (p + 45);
	memcpy (job->game, data + fixed, name);
	job->game[name] = 0;
	return !job->game[0] || MT_IsSafeGame (job->game);
}

/* Ask until the server answers or the time is up. */
static qboolean MT_Contact (mt_job_t *job, double timeout)
{
	byte			 hello[MT_HELLO_SIZE], data[MT_PACKET];
	const double	 deadline = Sys_DoubleTime () + timeout;
	double			 next = 0, interval = 0.25;
	uint32_t		 nonce;

	MT_Random ((byte *)&nonce, sizeof (nonce));
	memset (hello, 0, sizeof (hello));
	MT_Put32 (MT_PutHeader (hello, MT_HELLO), nonce);
	while (!MT_Cancelled ())
	{
		struct qsockaddr from;
		sys_socket_t	 socket = INVALID_SOCKET;
		const double	 now = Sys_DoubleTime ();
		int				 length;

		if (now >= deadline)
			return false;
		if (now >= next)
		{
			for (int i = 0; i < job->num_addresses; ++i)
			{
				const sys_socket_t out = job->sockets[job->addresses[i].qsa_family == AF_INET6];
				if (out != INVALID_SOCKET)
					MT_SendTo (out, &job->addresses[i], hello, sizeof (hello));
			}
			next = now + interval;
			interval = q_min (interval * 1.5, 1.0);
		}
		length = MT_Receive (job, data, sizeof (data), &from, &socket, 0.02);
		if (length < 0)
			SDL_Delay (5);
		if (length <= 0 || !MT_ReadAck (job, data, length, nonce))
			continue;
		for (int i = 0; i < job->num_addresses; ++i)
			if (MT_SamePeer (&from, &job->addresses[i]))
			{
				job->socket = socket;
				job->address = job->addresses[i];
				return true;
			}
	}
	return false;
}

static void MT_NoteProgress (mt_job_t *job, int bytes)
{
	const double now = Sys_DoubleTime ();
	SDL_LockMutex (mt_client.mutex);
	mt_client.info.bytes_done += bytes;
	job->rate_bytes += bytes;
	if (now - job->rate_time >= 0.5)
	{
		const double rate = (double)job->rate_bytes / (now - job->rate_time);
		double		*shown = &mt_client.info.bytes_per_second;
		*shown = *shown > 0 ? *shown * 0.7 + rate * 0.3 : rate;
		job->rate_time = now;
		job->rate_bytes = 0;
	}
	SDL_UnlockMutex (mt_client.mutex);
}

static int MT_UnitAt (const mt_job_t *job, uint64_t block)
{
	int low = 0, high = job->num_units - 1;
	while (low < high)
	{
		const int middle = (low + high + 1) / 2;
		if (job->units[middle].base <= block)
			low = middle;
		else
			high = middle - 1;
	}
	return low;
}

static int MT_BlockLength (const mt_unit_t *unit, uint32_t block)
{
	return (int)q_min (unit->size - (uint64_t)block * MT_BLOCK, (uint64_t)MT_BLOCK);
}

typedef struct
{
	byte	 packet[MT_HEADER + 23 + MT_REQUEST_RANGES * 10];
	int		 ranges, blocks;
	uint32_t file, next_block;
} mt_request_t;

static void MT_FlushRequest (mt_job_t *job, mt_request_t *request)
{
	byte *p;
	if (!request->ranges)
		return;
	p = MT_PutHeader (request->packet, MT_GET);
	p = MT_Put64 (p, job->cookie);
	memcpy (p, job->id, 8);
	p = MT_Put32 (p + 8, job->session);
	p = MT_Put16 (p, job->request++);
	*p = (byte)request->ranges;
	MT_SendTo (job->socket, &job->address, request->packet, MT_HEADER + 23 + request->ranges * 10);
	request->ranges = request->blocks = 0;
}

static void MT_AskFor (mt_job_t *job, mt_request_t *request, uint64_t number, double now)
{
	const mt_unit_t *unit = &job->units[MT_UnitAt (job, number)];
	const uint32_t	 block = unit->first_block + (uint32_t)(number - unit->base);
	mt_slot_t		*slot = &job->slots[number % MT_WINDOW];
	byte			*range = request->packet + MT_HEADER + 23 + (request->ranges - 1) * 10;

	if (request->ranges && request->file == unit->file && request->next_block == block &&
		MT_Get16 (range + 8) < MT_RANGE_BLOCKS)
		MT_Put16 (range + 8, MT_Get16 (range + 8) + 1);
	else
	{
		if (request->ranges == MT_REQUEST_RANGES)
			MT_FlushRequest (job, request);
		range = request->packet + MT_HEADER + 23 + request->ranges++ * 10;
		MT_Put16 (MT_Put32 (MT_Put32 (range, unit->file), block), 1);
	}
	request->file = unit->file;
	request->next_block = block + 1;
	slot->state = MT_SLOT_SENT;
	slot->request = job->request;
	slot->sent = now;
	/* Small requests give frequent timing samples. */
	if (++request->blocks >= 32)
		MT_FlushRequest (job, request);
}

/* Fetch every unit in order. Blocks may arrive in any order and are handed to
 * the sink strictly in sequence, so a partial file is always a clean prefix. */
static mt_pull_t MT_Pull (mt_job_t *job, mt_sink_t sink, qboolean count_progress)
{
	uint64_t  total = 0, deliver = 0, next = 0;
	int		  in_flight = 0, round_lost = 0, round_got = 0;
	double	  last_data = Sys_DoubleTime (), round_end = 0, round_rtt = 1e9;
	double	  floor_time = last_data, floor_next = 1e9;
	qboolean  round_full = false, slow_start = true;
	uint16_t  newest = job->request;
	mt_pull_t result = MT_PULL_DONE;
	byte	  data[MT_PACKET + 64];

	for (int i = 0; i < job->num_units; ++i)
	{
		job->units[i].base = total;
		total += job->units[i].blocks;
	}
	memset (job->slots, 0, MT_WINDOW * sizeof (*job->slots));
	if (job->window < 16)
		job->window = 16;
	while (deliver < total)
	{
		struct qsockaddr from;
		sys_socket_t	 socket;
		double			 now, resend, wait = 0.004;
		int				 length;

		if (MT_Cancelled ())
		{
			result = MT_PULL_CANCELLED;
			break;
		}
		while ((length = MT_Receive (job, data, sizeof (data), &from, &socket, wait)) != 0)
		{
			const byte *p = data + MT_HEADER;
			uint32_t	file, block;
			uint64_t	number;
			mt_unit_t  *unit;
			mt_slot_t  *slot;
			int			bytes;

			wait = 0;
			if (length < 0)
			{
				SDL_Delay (1);
				break;
			}
			if (length < MT_HEADER + 5 || !MT_IsPacket (data, length) || data[8] != MT_VERSION ||
				!MT_SamePeer (&from, &job->address) || MT_Get32 (p) != job->session)
				continue;
			if (data[9] == MT_ERR)
			{
				result = p[4] == MT_ERR_BUSY ? MT_PULL_BUSY : p[4] == MT_ERR_CHANGED ? MT_PULL_CHANGED :
					p[4] == MT_ERR_COOKIE ? MT_PULL_RECONTACT : MT_PULL_STOPPED;
				goto done;
			}
			if (data[9] != MT_DATA || length < MT_DATA_HEADER)
				continue;
			file = MT_Get32 (p + 6);
			block = MT_Get32 (p + 10);
			bytes = (int)MT_Get16 (p + 14);
			if (bytes != length - MT_DATA_HEADER || MT_Get32 (p + 16) != MT_DataCRC (data, bytes))
				continue;
			if (file == MT_LIST_FILE)
				unit = job->units[0].file == file ? &job->units[0] : NULL;
			else
				unit = job->unit_of_file && file < (uint32_t)job->list.count && job->unit_of_file[file] >= 0 ?
					&job->units[job->unit_of_file[file]] : NULL;
			if (!unit || block < unit->first_block || block - unit->first_block >= unit->blocks ||
				bytes != MT_BlockLength (unit, block))
				continue;
			number = unit->base + block - unit->first_block;
			if (number < deliver || number >= next)
				continue;
			slot = &job->slots[number % MT_WINDOW];
			if (slot->state != MT_SLOT_SENT && slot->state != MT_SLOT_LOST)
				continue;
			now = Sys_DoubleTime ();
			if ((uint16_t)MT_Get16 (p + 4) == slot->request)
			{
				const double sample = now - slot->sent;
				job->rtt = job->rtt > 0 ? job->rtt * 0.9 + sample * 0.1 : sample;
				round_rtt = q_min (round_rtt, sample);
				floor_next = q_min (floor_next, sample);
				if (job->rtt_floor <= 0 || sample < job->rtt_floor)
					job->rtt_floor = sample;
			}
			if ((int16_t)((uint16_t)MT_Get16 (p + 4) - newest) > 0)
				newest = (uint16_t)MT_Get16 (p + 4);
			if (slot->state == MT_SLOT_SENT)
				--in_flight;
			slot->state = MT_SLOT_HAVE;
			slot->length = (uint16_t)bytes;
			memcpy (job->blocks + (number % MT_WINDOW) * MT_BLOCK, data + MT_DATA_HEADER, bytes);
			last_data = now;
			++round_got;
			if (count_progress)
				MT_NoteProgress (job, bytes);
		}
		while (deliver < total && job->slots[deliver % MT_WINDOW].state == MT_SLOT_HAVE)
		{
			const int		 index = MT_UnitAt (job, deliver);
			const mt_unit_t *unit = &job->units[index];
			mt_slot_t		*slot = &job->slots[deliver % MT_WINDOW];
			if (!sink (job, index, (unit->first_block + (deliver - unit->base)) * MT_BLOCK,
					job->blocks + (deliver % MT_WINDOW) * MT_BLOCK, slot->length))
			{
				result = MT_PULL_LOCAL_ERROR;
				goto done;
			}
			slot->state = MT_SLOT_FREE;
			++deliver;
		}
		now = Sys_DoubleTime ();
		if (now - last_data > MT_SILENCE)
		{
			result = MT_PULL_RECONTACT;
			break;
		}
		resend = CLAMP (0.3, job->rtt * 2.5 + 0.05, 3.0);
		for (uint64_t i = deliver; i < next; ++i)
		{
			mt_slot_t *slot = &job->slots[i % MT_WINDOW];
			if (slot->state != MT_SLOT_SENT)
				continue;
			if (now - slot->sent > resend ||
				((int16_t)(newest - slot->request) > 3 && now - slot->sent > job->rtt * 1.25 + 0.01))
			{
				slot->state = MT_SLOT_LOST;
				--in_flight;
				++round_lost;
			}
		}
		if (now - last_data > resend)
		{
			/* Nothing at all arrives: probe instead of flooding. */
			job->window = 4;
			slow_start = true;
		}
		if (now >= round_end)
		{
			if (round_got + round_lost > 0)
			{
				const double queued = round_got && round_rtt < 1e8 ? round_rtt - job->rtt_floor : 0;
				/* A few stray losses are normal on wireless links. */
				if (queued > MT_QUEUE_TARGET || round_lost * 12 > round_got + round_lost)
				{
					const double scale = (job->rtt_floor + MT_QUEUE_TARGET * 0.5) / q_max (round_rtt, 0.001);
					job->window *= queued > MT_QUEUE_TARGET ? CLAMP (0.6, scale, 0.95) : 0.7;
					slow_start = false;
				}
				else if (round_full)
					job->window += slow_start ? job->window : q_max (4.0, job->window * 0.1);
				job->window = CLAMP (4.0, job->window, MT_WINDOW * 0.75);
			}
			if (now - floor_time > 20.0)
			{
				/* Follow a route that became slower. */
				if (floor_next < 1e8)
					job->rtt_floor = floor_next;
				floor_next = 1e9;
				floor_time = now;
			}
			round_end = now + q_max (job->rtt, 0.02);
			round_lost = round_got = 0;
			round_rtt = 1e9;
			round_full = false;
		}
		{
			mt_request_t request;
			int			 budget = (int)job->window - in_flight;
			request.ranges = request.blocks = 0;
			request.file = request.next_block = 0;
			if (budget >= q_min (8, (int)job->window / 4))
			{
				for (uint64_t i = deliver; i < next && budget > 0; ++i)
					if (job->slots[i % MT_WINDOW].state == MT_SLOT_LOST)
					{
						MT_AskFor (job, &request, i, now);
						++in_flight;
						--budget;
					}
				while (budget > 0 && next < total && next < deliver + MT_WINDOW)
				{
					MT_AskFor (job, &request, next++, now);
					++in_flight;
					--budget;
				}
				MT_FlushRequest (job, &request);
			}
			if (in_flight >= (int)job->window * 3 / 4)
				round_full = true;
		}
	}
done:
	return result;
}

static void MT_SayGoodbye (mt_job_t *job)
{
	byte packet[MT_HEADER + 20], *p = MT_PutHeader (packet, MT_BYE);
	p = MT_Put64 (p, job->cookie);
	memcpy (p, job->id, 8);
	MT_Put32 (p + 8, job->session);
	if (job->socket != INVALID_SOCKET)
		MT_SendTo (job->socket, &job->address, packet, sizeof (packet));
}

static qboolean MT_ListSink (mt_job_t *job, int unit, uint64_t offset, const byte *data, int length)
{
	(void)unit;
	memcpy (job->list_data + offset, data, length);
	return true;
}

/* Wait without holding up a cancel. */
static qboolean MT_Pause (double seconds)
{
	const double until = Sys_DoubleTime () + seconds;
	while (!MT_Cancelled () && Sys_DoubleTime () < until)
		SDL_Delay (20);
	return !MT_Cancelled ();
}

static mt_pull_t MT_FetchList (mt_job_t *job)
{
	mt_unit_t	unit = {MT_LIST_FILE, job->list_size, 0, 0, (job->list_size + MT_BLOCK - 1) / MT_BLOCK};
	qs_sha256_t sha;
	byte		digest[32];
	mt_pull_t	result;

	if (job->list_size < 8 || job->list_size > MT_MAX_LIST)
		return MT_PULL_LOCAL_ERROR;
	free (job->units);
	free (job->unit_of_file);
	job->unit_of_file = NULL;
	job->units = NULL;
	job->num_units = 0;
	free (job->list_data);
	job->list_data = (byte *)malloc (job->list_size);
	if (!job->list_data)
		return MT_PULL_LOCAL_ERROR;
	job->units = &unit;
	job->num_units = 1;
	result = MT_Pull (job, MT_ListSink, false);
	job->units = NULL;
	job->num_units = 0;
	if (result != MT_PULL_DONE)
		return result;
	QS_SHA256Init (&sha);
	QS_SHA256Update (&sha, job->list_data, job->list_size);
	QS_SHA256Final (&sha, digest);
	MT_FreeList (&job->list);
	if (memcmp (digest, job->id, sizeof (digest)) || !MT_ReadList (job->list_data, job->list_size, &job->list))
		return MT_PULL_LOCAL_ERROR;
	return MT_PULL_DONE;
}

static qboolean MT_SameContents (const mt_file_t *wanted, mt_file_t *have)
{
	return have && have->size == wanted->size && MT_FingerprintFile (have) &&
		!memcmp (have->print, wanted->print, MT_PRINT);
}

static qboolean MT_StagedPath (const mt_job_t *job, const char *path, const char *suffix, char *out, size_t size)
{
	return (size_t)q_snprintf (out, size, "%s/%s%s", job->staging, path, suffix) < size;
}

static qboolean MT_FileSink (mt_job_t *job, int index, uint64_t offset, const byte *data, int length)
{
	const mt_unit_t *unit = &job->units[index];
	const mt_file_t *file = &job->list.files[unit->file];
	char			 part[MAX_OSPATH], final[MAX_OSPATH];

	if (!MT_StagedPath (job, file->path, ".part", part, sizeof (part)) ||
		!MT_StagedPath (job, file->path, "", final, sizeof (final)))
		return false;
	if (!job->part || job->part_unit != index)
	{
		if (job->part)
			fclose (job->part);
		job->part = Dir_CreateParents (part) ? Sys_fopen (part, unit->first_block ? "r+b" : "wb") : NULL;
		job->part_unit = index;
		if (!job->part || Sys_fseek (job->part, (qfileofs_t)offset, SEEK_SET))
			goto failed;
		SDL_LockMutex (mt_client.mutex);
		q_strlcpy (mt_client.info.file, file->path, sizeof (mt_client.info.file));
		SDL_UnlockMutex (mt_client.mutex);
	}
	if (fwrite (data, 1, length, job->part) != (size_t)length)
		goto failed;
	if (offset + length == unit->size)
	{
		byte	 print[MT_PRINT];
		const int closed = fclose (job->part);
		job->part = NULL;
		if (closed)
			goto failed;
		/* A bad file is left out here and asked for again by the next pass. */
		if (!MT_HashFile (part, file->size, print) || memcmp (print, file->print, MT_PRINT))
			Sys_remove (part);
		else if (Sys_rename (part, final))
			goto failed;
		else
		{
			SDL_LockMutex (mt_client.mutex);
			++mt_client.info.files_done;
			SDL_UnlockMutex (mt_client.mutex);
		}
	}
	return true;
failed:
	q_snprintf (job->error, sizeof (job->error), "Could not write %s; check free disk space", file->path);
	return false;
}

/* List what still has to come from the server, after using every matching file
 * that is already on this machine. */
static qboolean MT_PlanDownload (mt_job_t *job, mt_list_t *sources, int num_sources, qboolean place)
{
	uint64_t done = 0, total = 0;
	int		 files = 0;

	free (job->units);
	free (job->unit_of_file);
	job->num_units = 0;
	job->units = (mt_unit_t *)calloc (job->list.count + 1, sizeof (*job->units));
	job->unit_of_file = (int *)malloc ((job->list.count + 1) * sizeof (int));
	if (!job->units || !job->unit_of_file)
		return false;
	for (int i = 0; i < job->list.count; ++i)
	{
		const mt_file_t *file = &job->list.files[i];
		char			 staged[MAX_OSPATH], part[MAX_OSPATH];
		uint64_t		 size;
		int64_t			 mtime;
		mt_unit_t		*unit;
		const mt_file_t *source = NULL;

		job->unit_of_file[i] = -1;
		if (MT_Cancelled ())
			return false;
		if (!MT_StagedPath (job, file->path, "", staged, sizeof (staged)) ||
			!MT_StagedPath (job, file->path, ".part", part, sizeof (part)))
			return false;
		if (Dir_FileInfo (staged, &size, &mtime))
		{
			byte print[MT_PRINT];
			if (size == file->size && MT_HashFile (staged, size, print) && !memcmp (print, file->print, MT_PRINT))
				continue;
			if (place)
				Sys_remove (staged);
		}
		for (int s = 0; s < num_sources && !source; ++s)
		{
			mt_file_t *candidate = MT_FindFile (&sources[s], file->path);
			if (MT_SameContents (file, candidate))
				source = candidate;
		}
		if (source)
		{
			if (!place || (Dir_CreateParents (staged) && Dir_LinkOrCopy (source->full, staged)))
				continue;
			q_snprintf (job->error, sizeof (job->error), "Could not copy %s; check free disk space", file->path);
			return false;
		}
		if (!file->size)
		{
			FILE *empty = place && Dir_CreateParents (staged) ? Sys_fopen (staged, "wb") : NULL;
			if (empty)
				fclose (empty);
			continue;
		}
		unit = &job->units[job->num_units];
		unit->file = i;
		unit->size = file->size;
		if (Dir_FileInfo (part, &size, &mtime))
		{
			if (size < file->size)
				unit->first_block = (uint32_t)(size / MT_BLOCK);
			else if (place)
				Sys_remove (part);
		}
		unit->blocks = (file->size + MT_BLOCK - 1) / MT_BLOCK - unit->first_block;
		job->unit_of_file[i] = job->num_units++;
		total += file->size;
		done += (uint64_t)unit->first_block * MT_BLOCK;
		++files;
	}
	/* The last look finds nothing left: keep the totals on screen. */
	if (place && !job->num_units)
		return true;
	SDL_LockMutex (mt_client.mutex);
	mt_client.info.bytes_total = total;
	mt_client.info.bytes_done = done;
	mt_client.info.files_total = files;
	mt_client.info.files_done = 0;
	SDL_UnlockMutex (mt_client.mutex);
	job->rate_time = Sys_DoubleTime ();
	job->rate_bytes = 0;
	return true;
}

typedef struct
{
	const char *game;
	char		paths[32][MAX_OSPATH];
	int			count;
} mt_folders_t;

/* Folders are named <game>-<16 hex digits>. */
static qboolean MT_CollectFolder (const char *name, const char *path, qboolean directory, void *context)
{
	mt_folders_t *folders = (mt_folders_t *)context;
	const size_t  length = strlen (folders->game);
	if (directory && folders->count < (int)countof (folders->paths) && !q_strncasecmp (name, folders->game, length) &&
		name[length] == '-' && strlen (name) == length + 17 && strspn (name + length + 1, "0123456789abcdef") == 16)
		q_strlcpy (folders->paths[folders->count++], path, MAX_OSPATH);
	return true;
}

static mt_folders_t *MT_FindFolders (const char *root, const char *kind, const char *game)
{
	mt_folders_t *folders = (mt_folders_t *)calloc (1, sizeof (*folders));
	char		  path[MAX_OSPATH];
	if (!folders)
		return NULL;
	folders->game = game;
	if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", root, kind) < sizeof (path) &&
		Sys_FileType (path) == FS_ENT_DIRECTORY && !Dir_IsLink (path))
		Dir_Visit (path, MT_CollectFolder, folders);
	return folders;
}

static void MT_MarkComplete (const char *folder)
{
	char  path[MAX_OSPATH];
	FILE *file;
	if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", folder, MT_COMPLETE_FILE) >= sizeof (path))
		return;
	file = Sys_fopen (path, "wb");
	if (file)
	{
		/* Rewritten on every use: its date tells which copies are stale. */
		fputs ("Copy of a server's mod, kept apart from the installed one.\n", file);
		fclose (file);
	}
}

static void MT_PruneCopies (const char *root, const char *game, const char *current)
{
	mt_folders_t *folders = MT_FindFolders (root, MT_COPIES_FOLDER, game);
	while (folders && folders->count > MT_COPIES_KEPT)
	{
		int		oldest = -1;
		int64_t oldest_time = 0;
		for (int i = 0; i < folders->count; ++i)
		{
			char	 marker[MAX_OSPATH];
			uint64_t size;
			int64_t	 mtime = 0;
			if (!strcmp (folders->paths[i], current))
				continue;
			if ((size_t)q_snprintf (marker, sizeof (marker), "%s/%s", folders->paths[i], MT_COMPLETE_FILE) >= sizeof (marker) ||
				!Dir_FileInfo (marker, &size, &mtime))
				mtime = 0;
			if (oldest < 0 || mtime < oldest_time)
			{
				oldest = i;
				oldest_time = mtime;
			}
		}
		if (oldest < 0)
			break;
		Dir_RemoveTree (folders->paths[oldest]);
		q_strlcpy (folders->paths[oldest], folders->paths[--folders->count], MAX_OSPATH);
	}
	free (folders);
}

static void MT_DropStagings (const char *root, const char *game)
{
	mt_folders_t *folders = MT_FindFolders (root, MT_DOWNLOAD_FOLDER, game);
	for (int i = 0; folders && i < folders->count; ++i)
		Dir_RemoveTree (folders->paths[i]);
	free (folders);
}

/* Whether a folder holds exactly the server's files (others do not matter). */
static qboolean MT_FolderMatches (const mt_job_t *job, mt_list_t *have, qboolean all)
{
	for (int i = 0; i < job->list.count; ++i)
	{
		const mt_file_t *file = &job->list.files[i];
		if (MT_Cancelled ())
			return false;
		if ((all || MT_PathMatters (file->path)) && !MT_SameContents (file, MT_FindFile (have, file->path)))
			return false;
	}
	return true;
}

#define MT_MAX_SOURCES 64

static modtransfer_result_t MT_Fail (const char *message)
{
	SDL_LockMutex (mt_client.mutex);
	q_strlcpy (mt_client.info.message, message, sizeof (mt_client.info.message));
	SDL_UnlockMutex (mt_client.mutex);
	return MODTRANSFER_ERROR;
}

/* Everything after the server said that it offers a mod. *retry asks the caller
 * to start again because the server's files changed. */
static modtransfer_result_t MT_Synchronise (mt_job_t *job, qboolean *retry)
{
	mt_list_t			 sources[MT_MAX_SOURCES];
	int					 num_sources = 1;
	modtransfer_result_t result = MODTRANSFER_ERROR;
	char				 installed[MAX_OSPATH], copy[MAX_OSPATH], path[MAX_OSPATH], hex[17];
	qboolean			 exists = false, bad_copy = false;
	const char *const	 root = mt_client.write_root;
	mt_pull_t			 pulled;

	memset (sources, 0, sizeof (sources));
	/* A new number for every list: late packets of an old one never match. */
	MT_Random ((byte *)&job->session, sizeof (job->session));
	for (;;)
	{
		pulled = MT_FetchList (job);
		if (pulled != MT_PULL_BUSY)
			break;
		MT_SetState (MODTRANSFER_WAITING, "The server is busy with other downloads");
		if (!MT_Pause (2.0))
			return MODTRANSFER_NONE;
	}
	if (pulled == MT_PULL_CANCELLED)
		return MODTRANSFER_NONE;
	if (pulled == MT_PULL_CHANGED || pulled == MT_PULL_RECONTACT)
	{
		*retry = true;
		return MODTRANSFER_NONE;
	}
	if (pulled != MT_PULL_DONE)
		return pulled == MT_PULL_STOPPED ? MODTRANSFER_NOT_OFFERED : MT_Fail ("The server sent an unusable file list");

	MT_SetState (MODTRANSFER_CHECKING, "Comparing files...");
	MT_ToHex (job->id, 8, hex);
	if ((size_t)q_snprintf (installed, sizeof (installed), "%s/" COM_MODS_FOLDER "/%s", root, job->game) >= sizeof (installed) ||
		(size_t)q_snprintf (copy, sizeof (copy), "%s/%s/%s-%s", root, MT_COPIES_FOLDER, job->game, hex) >= sizeof (copy) ||
		(size_t)q_snprintf (job->staging, sizeof (job->staging), "%s/%s/%s-%s", root, MT_DOWNLOAD_FOLDER, job->game, hex) >= sizeof (job->staging))
		return MT_Fail ("The game folder's path is too long");
	for (int i = 0; i < mt_client.source.num_roots; ++i)
		if ((size_t)q_snprintf (path, sizeof (path), "%s/%s", mt_client.source.roots[i], job->game) < sizeof (path) &&
			Sys_FileType (path) == FS_ENT_DIRECTORY)
		{
			/* A folder with only the player's settings is not the mod. */
			exists |= COM_IsPlayableGameDir (path) || !strcmp (path, installed);
			MT_ListFolder (&sources[0], path, &mt_client.cancel);
		}
	MT_SortList (&sources[0]);
	if (exists && MT_FolderMatches (job, &sources[0], false))
	{
		result = MODTRANSFER_MATCH;
		goto done;
	}
	if (exists && Sys_FileType (copy) == FS_ENT_DIRECTORY)
	{
		MT_ListFolder (&sources[num_sources], copy, &mt_client.cancel);
		MT_SortList (&sources[num_sources]);
		if (MT_FolderMatches (job, &sources[num_sources++], true))
		{
			result = MODTRANSFER_SERVER_COPY;
			goto done;
		}
		bad_copy = true;
	}
	if (MT_Cancelled ())
		goto done;
	/* Files kept from other copies and unfinished downloads save time too. */
	for (int kind = 0; kind < 2; ++kind)
	{
		mt_folders_t *folders = MT_FindFolders (root, kind ? MT_DOWNLOAD_FOLDER : MT_COPIES_FOLDER, job->game);
		for (int i = 0; folders && i < folders->count && num_sources < MT_MAX_SOURCES; ++i)
			if (strcmp (folders->paths[i], job->staging) && strcmp (folders->paths[i], copy))
			{
				MT_ListFolder (&sources[num_sources], folders->paths[i], &mt_client.cancel);
				MT_SortList (&sources[num_sources++]);
			}
		free (folders);
	}
	if (!MT_PlanDownload (job, sources, num_sources, false))
		goto failed;
	MT_SaveKnown ();
	SDL_LockMutex (mt_client.mutex);
	mt_client.info.installed = exists;
	SDL_UnlockMutex (mt_client.mutex);
	MT_SetState (MODTRANSFER_NEEDED, "");
	while (!MT_AtomicGet (&mt_client.proceed))
	{
		if (MT_Cancelled ())
			goto done;
		SDL_Delay (5);
	}
	{
		uint64_t available;
		if (Dir_FreeSpace (root, &available) &&
			available < mt_client.info.bytes_total - mt_client.info.bytes_done + (64u << 20))
		{
			result = MT_Fail ("Not enough free disk space for this mod");
			goto done;
		}
	}
	for (int pass = 0;; ++pass)
	{
		MT_SetState (MODTRANSFER_DOWNLOADING, "");
		if (!MT_PlanDownload (job, sources, num_sources, true))
			goto failed;
		if (!job->num_units)
			break;
		if (pass == 4)
		{
			q_strlcpy (job->error, "Files keep arriving damaged", sizeof (job->error));
			goto failed;
		}
		pulled = MT_Pull (job, MT_FileSink, true);
		if (job->part)
			fclose (job->part);
		job->part = NULL;
		if (pulled == MT_PULL_DONE)
			continue;
		--pass; /* only damage counts */
		if (pulled == MT_PULL_LOCAL_ERROR)
			goto failed;
		if (pulled == MT_PULL_CANCELLED)
			goto done;
		if (pulled == MT_PULL_STOPPED)
		{
			q_strlcpy (job->error, "The server turned downloads off", sizeof (job->error));
			goto failed;
		}
		if (pulled == MT_PULL_CHANGED)
		{
			*retry = true;
			goto done;
		}
		if (pulled == MT_PULL_BUSY)
		{
			MT_SetState (MODTRANSFER_WAITING, "The server is busy with other downloads");
			if (!MT_Pause (2.0))
				goto done;
			continue;
		}
		{
			byte before[32];
			memcpy (before, job->id, sizeof (before));
			MT_SetState (MODTRANSFER_WAITING, "Waiting for the server...");
			if (!MT_Contact (job, MT_RECONTACT))
			{
				q_strlcpy (job->error, "The server stopped responding", sizeof (job->error));
				goto failed;
			}
			if (job->status != MT_STATUS_READY || memcmp (before, job->id, sizeof (before)))
			{
				*retry = true;
				goto done;
			}
		}
	}
	MT_SetState (MODTRANSFER_INSTALLING, "Installing...");
	if (!exists)
	{
		if (!Dir_CreateParents (installed) || !Dir_Move (job->staging, installed))
		{
			result = MT_Fail ("Could not move the mod into the game folder");
			goto done;
		}
		result = MODTRANSFER_INSTALLED;
	}
	else
	{
		if (!Dir_CreateParents (copy) || (bad_copy && !Dir_RemoveTree (copy)) || !Dir_Move (job->staging, copy))
		{
			result = MT_Fail ("Could not store the server's copy of the mod");
			goto done;
		}
		result = MODTRANSFER_SERVER_COPY;
	}
	MT_DropStagings (root, job->game);
	goto done;

failed:
	if (!MT_Cancelled ())
		result = MT_Fail (job->error[0] ? job->error : "The mod could not be downloaded");
done:
	if (MT_Cancelled ())
		result = MODTRANSFER_NONE;
	if (result == MODTRANSFER_SERVER_COPY)
	{
		MT_MarkComplete (copy);
		MT_PruneCopies (root, job->game, copy);
		SDL_LockMutex (mt_client.mutex);
		q_strlcpy (mt_client.info.overlay, copy, sizeof (mt_client.info.overlay));
		SDL_UnlockMutex (mt_client.mutex);
	}
	MT_SaveKnown ();
	for (int i = 0; i < MT_MAX_SOURCES; ++i)
		MT_FreeList (&sources[i]);
	return result;
}

static modtransfer_result_t MT_RunClient (mt_job_t *job)
{
	const double deadline = Sys_DoubleTime () + mt_client.timeout;
	int			 restarts = 0;

	if (!job->slots || !job->blocks)
		return MT_Fail ("Out of memory");
	if (!MT_Resolve (job, mt_client.server))
		return MODTRANSFER_NO_REPLY;
	while (!MT_Cancelled ())
	{
		const qboolean named = mt_client.expected[0] != 0;
		const double   left = deadline - Sys_DoubleTime ();
		qboolean	   retry = false;

		if (!MT_Contact (job, restarts ? MT_RECONTACT : q_max (left, 0.05)))
			return MT_Cancelled () ? MODTRANSFER_NONE :
				restarts ? MT_Fail ("The server stopped responding") : MODTRANSFER_NO_REPLY;
		SDL_LockMutex (mt_client.mutex);
		q_strlcpy (mt_client.info.game, job->game, sizeof (mt_client.info.game));
		q_strlcpy (mt_client.info.server_version, job->version, sizeof (mt_client.info.server_version));
		SDL_UnlockMutex (mt_client.mutex);
		if (named && q_strcasecmp (job->game, mt_client.expected) && left > 0)
		{
			/* It announced this game but has not switched to it yet. */
			MT_SetState (MODTRANSFER_WAITING, "Waiting for the server to change games...");
			MT_Pause (0.5);
			continue;
		}
		if (!mt_client.compare)
			return MODTRANSFER_NOT_OFFERED;
		if (job->status == MT_STATUS_PREPARING)
		{
			MT_SetState (MODTRANSFER_WAITING, "The server is preparing its file list...");
			MT_Pause (0.25);
			restarts = q_max (restarts, 1);
			continue;
		}
		if (job->status != MT_STATUS_READY || !job->game[0] || MT_IsOfficialGame (job->game))
			return MODTRANSFER_NOT_OFFERED;
		{
			const modtransfer_result_t result = MT_Synchronise (job, &retry);
			MT_SayGoodbye (job);
			if (!retry)
				return result;
		}
		if (++restarts > 5)
			return MT_Fail ("The server's files keep changing");
		MT_SetState (MODTRANSFER_WAITING, "The server's files changed; checking again...");
	}
	return MODTRANSFER_NONE;
}

static int MT_ClientThread (void *unused)
{
	mt_job_t			*job = (mt_job_t *)calloc (1, sizeof (*job));
	modtransfer_result_t result = MODTRANSFER_ERROR;

	(void)unused;
	if (job)
	{
		job->sockets[0] = job->sockets[1] = job->socket = INVALID_SOCKET;
		job->slots = (mt_slot_t *)calloc (MT_WINDOW, sizeof (*job->slots));
		job->blocks = (byte *)malloc (MT_WINDOW * MT_BLOCK);
		result = MT_RunClient (job);
		MT_CloseSockets (job);
		MT_FreeList (&job->list);
		free (job->units);
		free (job->unit_of_file);
		free (job->list_data);
		free (job->slots);
		free (job->blocks);
		free (job);
	}
	SDL_LockMutex (mt_client.mutex);
	mt_client.info.result = result;
	mt_client.info.state = MODTRANSFER_FINISHED;
	SDL_UnlockMutex (mt_client.mutex);
	return 0;
}

static void MT_JoinClient (void)
{
	if (mt_client.thread)
		SDL_WaitThread (mt_client.thread, NULL);
	mt_client.thread = NULL;
}

qboolean ModTransfer_Start (const char *server, const char *expected_game, double timeout)
{
	if (!mt_client.mutex || !server || !*server || strlen (server) >= sizeof (mt_client.server))
		return false;
	ModTransfer_Cancel ();
	memset (&mt_client.info, 0, sizeof (mt_client.info));
	mt_client.info.state = MODTRANSFER_CHECKING;
	q_strlcpy (mt_client.info.message, "Checking the server's mod...", sizeof (mt_client.info.message));
	q_strlcpy (mt_client.server, server, sizeof (mt_client.server));
	q_strlcpy (mt_client.expected, expected_game ? expected_game : "", sizeof (mt_client.expected));
	mt_client.timeout = timeout;
	mt_client.compare = cl_allowdownload.value != 0;
	q_strlcpy (mt_client.write_root, COM_GetWriteRoot (), sizeof (mt_client.write_root));
	MT_CopyRoots (&mt_client.source);
	MT_AtomicSet (&mt_client.cancel, 0);
	MT_AtomicSet (&mt_client.proceed, 0);
	mt_client.thread = SDL_CreateThread (MT_ClientThread, "mod download", NULL);
	if (!mt_client.thread)
		mt_client.info.state = MODTRANSFER_IDLE;
	return mt_client.thread != NULL;
}

void ModTransfer_Proceed (void)
{
	MT_AtomicSet (&mt_client.proceed, 1);
}

/* Also called to put a finished transfer away. The worker looks at the flag
 * every few milliseconds, except while a name is being resolved. */
void ModTransfer_Cancel (void)
{
	if (!mt_client.mutex)
		return;
	MT_AtomicSet (&mt_client.cancel, 1);
	MT_JoinClient ();
	mt_client.info.state = MODTRANSFER_IDLE;
}

void ModTransfer_GetInfo (modtransfer_info_t *info)
{
	if (!mt_client.mutex)
	{
		memset (info, 0, sizeof (*info));
		return;
	}
	SDL_LockMutex (mt_client.mutex);
	*info = mt_client.info;
	SDL_UnlockMutex (mt_client.mutex);
}

//============================================================================

void ModTransfer_Init (void)
{
	Cvar_RegisterVariable (&sv_allowdownload);
	Cvar_RegisterVariable (&sv_downloadrate);
	if (!isDedicated)
		Cvar_RegisterVariable (&cl_allowdownload);
	mt_known_mutex = SDL_CreateMutex ();
	mt_server.send_mutex = SDL_CreateMutex ();
	mt_server.wake = SDL_CreateSemaphore (0);
	mt_server.queue = (mt_inbound_t *)malloc (MT_QUEUE * sizeof (*mt_server.queue));
	if (!mt_known_mutex || !mt_server.send_mutex || !mt_server.wake || !mt_server.queue)
		return;
	mt_server.mutex = SDL_CreateMutex ();
	mt_client.mutex = SDL_CreateMutex ();
	if ((size_t)q_snprintf (mt_known_file, sizeof (mt_known_file), "%s/%s", COM_GetWriteRoot (), MT_PRINTS_FILE) >= sizeof (mt_known_file))
		mt_known_file[0] = 0;
}

void ModTransfer_Shutdown (void)
{
	ModTransfer_Cancel ();
	if (mt_server.thread)
	{
		MT_AtomicSet (&mt_server.quit, 1);
		SDL_SignalSemaphore (mt_server.wake);
		SDL_WaitThread (mt_server.thread, NULL);
		mt_server.thread = NULL;
	}
}
