/*
 * In-game updates from the public GitHub releases. See game_update.h.
 *
 * A worker thread asks for the latest release, downloads the package for this
 * platform, checks its SHA-256 against the one GitHub publishes, unpacks it
 * next to the installation and only then swaps files by renaming them. A
 * running program keeps its renamed files, so this works on Windows too; a
 * failed swap puts everything back.
 */
#include "quakedef.h"
#include "game_update.h"
#include "dir_util.h"
#include "json.h"
#include "sha256.h"
#include "q_ctype.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifdef USE_CURL
#include <curl/curl.h>
#include "miniz.h"
#endif

#define UPDATE_API	   "https://api.github.com/repos/ObeseCatLord/Quakespasm-VR/releases/latest"
#define UPDATE_PAGE	   "https://github.com/ObeseCatLord/Quakespasm-VR/releases/latest"
#define UPDATE_FOLDER  ".qsvr-update"
#define UPDATE_RECHECK 3600.0
#define UPDATE_MAX_PACKAGE ((uint64_t)1 << 30)
#define UPDATE_MAX_FILES   4096

#if defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
#define UPDATE_PACKAGE "quakespasm-vr-2.0-win-x64"
#define UPDATE_ARCHIVE UPDATE_PACKAGE ".zip"
#define UPDATE_PROGRAM "quakespasm-openvr.exe"
#elif defined(__linux__) && defined(__x86_64__)
#define UPDATE_PACKAGE "quakespasm-vr-2.0-linux-x64"
#define UPDATE_ARCHIVE UPDATE_PACKAGE ".tar.gz"
#define UPDATE_PROGRAM "bin/quakespasm-openvr.bin"
#elif defined(__linux__) && defined(__aarch64__)
#define UPDATE_PACKAGE "quakespasm-vr-2.0-linux-arm64"
#define UPDATE_ARCHIVE UPDATE_PACKAGE ".tar.gz"
#define UPDATE_PROGRAM "bin/quakespasm-openvr.bin"
#endif

cvar_t cl_updatecheck = {"cl_updatecheck", "1", CVAR_ARCHIVE};

#ifdef USE_SDL3
typedef SDL_AtomicInt update_atomic_t;
#define Update_AtomicGet SDL_GetAtomicInt
#define Update_AtomicSet SDL_SetAtomicInt
#else
typedef SDL_atomic_t update_atomic_t;
#define Update_AtomicGet SDL_AtomicGet
#define Update_AtomicSet SDL_AtomicSet
#endif

typedef struct
{
	char version[24], revision[41], url[512], sha256[65];
	uint64_t size;
} update_release_t;

typedef struct
{
	/* The folder holding the unpacked package. */
	char root[MAX_OSPATH];
	/* Set when the game folder only links to a versioned runtime elsewhere:
	 * the new one goes beside it and every link to the old one moves. */
	int	 num_links;
	char links[3][MAX_OSPATH], versions[MAX_OSPATH], leaf[MAX_QPATH];
} update_target_t;

static struct
{
	SDL_Mutex		  *mutex;
	SDL_Thread		  *thread;
	update_atomic_t	   cancel, running;
	game_update_info_t info;
	update_release_t   release;
	double			   checked;
	qboolean		   install; /* what the thread was started for */
	char			   game_folder[MAX_OSPATH];
	char			   api[512];
	qboolean		   test_server;
	update_target_t	   target;
} update;

int GameUpdate_CompareVersions (const char *a, const char *b)
{
	while (*a || *b)
	{
		char	  *end_a, *end_b;
		const long left = strtol (a, &end_a, 10), right = strtol (b, &end_b, 10);
		if (left != right)
			return left < right ? -1 : 1;
		if (end_a == a && end_b == b)
			break;
		a = *end_a == '.' ? end_a + 1 : end_a;
		b = *end_b == '.' ? end_b + 1 : end_b;
	}
	return 0;
}

void GameUpdate_GetInfo (game_update_info_t *info)
{
	if (!update.mutex)
	{
		memset (info, 0, sizeof (*info));
		return;
	}
	SDL_LockMutex (update.mutex);
	*info = update.info;
	SDL_UnlockMutex (update.mutex);
}

static void Update_SetState (game_update_state_t state, const char *message)
{
	SDL_LockMutex (update.mutex);
	update.info.state = state;
	q_strlcpy (update.info.message, message, sizeof (update.info.message));
	SDL_UnlockMutex (update.mutex);
}

static void Update_Join (void)
{
	if (update.thread)
		SDL_WaitThread (update.thread, NULL);
	update.thread = NULL;
}

void GameUpdate_OpenReleasePage (void)
{
	SDL_OpenURL (UPDATE_PAGE);
}

/* Full path of the running program, links resolved. */
static qboolean Update_ProgramPath (char *out, size_t size)
{
#ifdef _WIN32
	wchar_t	   wide[MAX_OSPATH];
	const DWORD length = GetModuleFileNameW (NULL, wide, countof (wide));
	if (!length || length >= countof (wide) || !WideCharToMultiByte (CP_UTF8, 0, wide, -1, out, (int)size, NULL, NULL))
		return false;
	for (; *out; ++out)
		if (*out == '\\')
			*out = '/';
	return true;
#else
	const ssize_t length = readlink ("/proc/self/exe", out, size - 1);
	if (length <= 0 || (size_t)length >= size - 1)
		return false;
	out[length] = 0;
	return true;
#endif
}

#if defined(USE_CURL) && defined(UPDATE_PACKAGE)

static qboolean Update_Cancelled (void)
{
	return Update_AtomicGet (&update.cancel) != 0;
}

static qboolean Update_Join2 (char *out, size_t size, const char *folder, const char *name)
{
	return (size_t)q_snprintf (out, size, "%s/%s", folder, name) < size;
}

#ifndef _WIN32
static void Update_Parent (char *path)
{
	char *slash = strrchr (path, '/');
	if (slash)
		*slash = 0;
}
#endif

static qboolean Update_Writable (const char *folder)
{
	char  path[MAX_OSPATH];
	FILE *file;
	if (!Update_Join2 (path, sizeof (path), folder, ".qsvr-write-test"))
		return false;
	file = Sys_fopen (path, "wb");
	if (!file)
		return false;
	fclose (file);
	return Sys_remove (path) == 0;
}

/* Only an unpacked release is ever changed. */
static const char *Update_FindTarget (const char *game_folder, update_target_t *target)
{
	const size_t program = strlen (UPDATE_PROGRAM);
	size_t		 length;

	memset (target, 0, sizeof (*target));
	if (!Update_ProgramPath (target->root, sizeof (target->root)))
		return "The game's own location is unknown";
#ifndef _WIN32
	{
		static const char *const names[] = {"quakespasm-openvr.bin", "bin/quakespasm-openvr.bin", "bin/vkquake"};
		for (size_t i = 0; i < countof (names); ++i)
		{
			char		link[MAX_OSPATH], *resolved;
			struct stat st;
			if (!Update_Join2 (link, sizeof (link), game_folder, names[i]) || lstat (link, &st) || !S_ISLNK (st.st_mode))
				continue;
			resolved = realpath (link, NULL);
			if (resolved && !strcmp (resolved, target->root))
				q_strlcpy (target->links[target->num_links++], link, sizeof (target->links[0]));
			free (resolved);
		}
		if (target->num_links)
		{
			/* <versions>/<version>/<leaf>/bin/<program> */
			char		versions[MAX_OSPATH];
			const char *leaf, *version;
			Update_Parent (target->root);
			Update_Parent (target->root);
			leaf = strrchr (target->root, '/');
			q_strlcpy (versions, target->root, sizeof (versions));
			Update_Parent (versions);
			version = strrchr (versions, '/');
			if (!leaf || !version ||
				!(strspn (version + 1, "0123456789abcdef") == 40 || (version[1] == 'v' && q_isdigit (version[2]))) ||
				strlen (leaf + 1) >= sizeof (target->leaf))
				return "This copy was not installed from a release package";
			q_strlcpy (target->leaf, leaf + 1, sizeof (target->leaf));
			Update_Parent (versions);
			q_strlcpy (target->versions, versions, sizeof (target->versions));
			for (int i = 0; i < target->num_links; ++i)
			{
				char folder[MAX_OSPATH];
				q_strlcpy (folder, target->links[i], sizeof (folder));
				Update_Parent (folder);
				if (!Update_Writable (folder))
					return "The game's folder cannot be written to";
			}
			return Update_Writable (target->versions) ? NULL : "The game's folder cannot be written to";
		}
	}
#endif
	length = strlen (target->root);
	if (length <= program + 1 || q_strcasecmp (target->root + length - program, UPDATE_PROGRAM) ||
		target->root[length - program - 1] != '/')
		return "This copy was not installed from a release package";
	target->root[length - program - 1] = 0;
#ifndef _WIN32
	{
		char path[MAX_OSPATH];
		if (!Update_Join2 (path, sizeof (path), target->root, "quakespasm-openvr") || Sys_FileType (path) != FS_ENT_FILE)
			return "This copy was not installed from a release package";
	}
#endif
	if (!Update_Writable (target->root))
		return "The game's folder cannot be written to";
	return NULL;
}

//============================================================================
// download

typedef struct
{
	FILE	   *file;
	char	   *text;
	size_t		text_size;
	qs_sha256_t sha;
	uint64_t	total;
} update_output_t;

static size_t Update_Write (void *data, size_t size, size_t count, void *context)
{
	update_output_t *output = (update_output_t *)context;
	const size_t	 bytes = size * count;

	if (Update_Cancelled ())
		return 0;
	if (output->file)
	{
		if (output->total + bytes > UPDATE_MAX_PACKAGE || fwrite (data, 1, bytes, output->file) != bytes)
			return 0;
		QS_SHA256Update (&output->sha, data, bytes);
		SDL_LockMutex (update.mutex);
		update.info.bytes_done += bytes;
		SDL_UnlockMutex (update.mutex);
	}
	else
	{
		char *text;
		if (output->text_size + bytes > 4 * 1024 * 1024)
			return 0;
		text = (char *)realloc (output->text, output->text_size + bytes + 1);
		if (!text)
			return 0;
		memcpy (text + output->text_size, data, bytes);
		output->text = text;
		output->text_size += bytes;
		text[output->text_size] = 0;
	}
	output->total += bytes;
	return bytes;
}

static int Update_Progress (void *context, curl_off_t total, curl_off_t now, curl_off_t up_total, curl_off_t up_now)
{
	(void)context; (void)total; (void)now; (void)up_total; (void)up_now;
	return Update_Cancelled ();
}

static qboolean Update_Fetch (const char *url, update_output_t *output, char *error, size_t error_size)
{
	CURL	*curl = curl_easy_init ();
	CURLcode result;
	long	 status = 0;

	if (!curl)
	{
		q_strlcpy (error, "Downloads are not available", error_size);
		return false;
	}
	curl_easy_setopt (curl, CURLOPT_URL, url);
	curl_easy_setopt (curl, CURLOPT_WRITEFUNCTION, Update_Write);
	curl_easy_setopt (curl, CURLOPT_WRITEDATA, output);
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt (curl, CURLOPT_PROTOCOLS_STR, update.test_server ? "http,https" : "https");
	curl_easy_setopt (curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
	curl_easy_setopt (curl, CURLOPT_PROTOCOLS, (long)(CURLPROTO_HTTPS | (update.test_server ? CURLPROTO_HTTP : 0)));
	curl_easy_setopt (curl, CURLOPT_REDIR_PROTOCOLS, (long)CURLPROTO_HTTPS);
#endif
	curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt (curl, CURLOPT_MAXREDIRS, 5L);
	curl_easy_setopt (curl, CURLOPT_USERAGENT, "vkQuake"); /* GitHub refuses requests without one */
	curl_easy_setopt (curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt (curl, CURLOPT_SSL_VERIFYHOST, 2L);
#ifndef _WIN32
	{
		/* The packaged library knows one distribution's certificate file. */
		static const char *const bundles[] = {"/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
			"/etc/ssl/ca-bundle.pem", "/etc/ssl/cert.pem"};
		for (size_t i = 0; i < countof (bundles); ++i)
			if (Sys_FileType (bundles[i]) == FS_ENT_FILE)
			{
				curl_easy_setopt (curl, CURLOPT_CAINFO, bundles[i]);
				break;
			}
	}
#endif
	curl_easy_setopt (curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt (curl, CURLOPT_CONNECTTIMEOUT, 15L);
	curl_easy_setopt (curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt (curl, CURLOPT_LOW_SPEED_TIME, 30L);
	curl_easy_setopt (curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt (curl, CURLOPT_XFERINFOFUNCTION, Update_Progress);
	result = curl_easy_perform (curl);
	curl_easy_getinfo (curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_cleanup (curl);
	if (result != CURLE_OK)
		q_snprintf (error, error_size, "Could not reach GitHub: %s", curl_easy_strerror (result));
	else if (status == 403 || status == 429)
		q_strlcpy (error, "GitHub is limiting requests; try again later", error_size);
	else if (status != 200)
		q_snprintf (error, error_size, "GitHub answered with status %ld", status);
	else
		return true;
	return false;
}

/* The first release of a series may be tagged v2.4 or v2.4.0. */
static qboolean Update_ParseRelease (const char *text, update_release_t *release)
{
	json_t			  *json = JSON_Parse (text);
	const jsonentry_t *assets;
	const char		  *tag, *revision;
	qboolean		   ok = false;

	memset (release, 0, sizeof (*release));
	if (!json)
		return false;
	tag = JSON_FindString (json->root, "tag_name");
	revision = JSON_FindString (json->root, "target_commitish");
	assets = JSON_Find (json->root, "assets", JSON_ARRAY);
	if (tag && *tag == 'v')
		++tag;
	if (!tag || !q_isdigit (*tag) || strspn (tag, "0123456789.") != strlen (tag) || strlen (tag) >= sizeof (release->version))
		goto done;
	q_strlcpy (release->version, tag, sizeof (release->version));
	if (revision && strlen (revision) == 40 && strspn (revision, "0123456789abcdef") == 40)
		q_strlcpy (release->revision, revision, sizeof (release->revision));
	ok = true;
	for (const jsonentry_t *asset = assets ? assets->firstchild : NULL; asset; asset = asset->next)
	{
		const char	 *name = JSON_FindString (asset, "name"), *url = JSON_FindString (asset, "browser_download_url");
		const char	 *digest = JSON_FindString (asset, "digest");
		const double *size = JSON_FindNumber (asset, "size");
		if (!name || strcmp (name, UPDATE_ARCHIVE) || !url || strlen (url) >= sizeof (release->url) ||
			(!update.test_server && strncmp (url, "https://github.com/ObeseCatLord/Quakespasm-VR/", 46)) ||
			!digest || strncmp (digest, "sha256:", 7) || strlen (digest) != 71 ||
			strspn (digest + 7, "0123456789abcdef") != 64 || !size || *size < 1 || *size > (double)UPDATE_MAX_PACKAGE)
			continue;
		q_strlcpy (release->url, url, sizeof (release->url));
		q_strlcpy (release->sha256, digest + 7, sizeof (release->sha256));
		release->size = (uint64_t)*size;
	}
done:
	JSON_Free (json);
	return ok;
}

//============================================================================
// unpacking

typedef struct
{
	char *paths[UPDATE_MAX_FILES];
	int	  count;
} update_files_t;

static void Update_FreeFiles (update_files_t *files)
{
	for (int i = 0; i < files->count; ++i)
		free (files->paths[i]);
	files->count = 0;
}

/* The path inside the package, which is one folder deep. */
static const char *Update_InnerPath (const char *path)
{
	const size_t length = strlen (UPDATE_PACKAGE);
	if (strncmp (path, UPDATE_PACKAGE "/", length + 1))
		return NULL;
	path += length + 1;
	return !*path || Dir_IsSafeRelativePath (path) ? path : NULL;
}

static FILE *Update_CreateFile (const char *folder, const char *path, update_files_t *files)
{
	char full[MAX_OSPATH];
	if (files->count >= UPDATE_MAX_FILES || !Update_Join2 (full, sizeof (full), folder, path) || !Dir_CreateParents (full))
		return NULL;
	files->paths[files->count] = (char *)malloc (strlen (path) + 1);
	if (!files->paths[files->count])
		return NULL;
	strcpy (files->paths[files->count++], path);
	return Sys_fopen (full, "wbx");
}

#ifdef _WIN32
static size_t Update_ZipWrite (void *context, mz_uint64 offset, const void *data, size_t size)
{
	(void)offset;
	return Update_Cancelled () ? 0 : fwrite (data, 1, size, (FILE *)context);
}

static size_t Update_ZipRead (void *context, mz_uint64 offset, void *data, size_t size)
{
	return _fseeki64 ((FILE *)context, (long long)offset, SEEK_SET) ? 0 : fread (data, 1, size, (FILE *)context);
}

static qboolean Update_Unpack (FILE *archive, const char *folder, update_files_t *files)
{
	mz_zip_archive zip;
	qboolean	   ok;

	memset (&zip, 0, sizeof (zip));
	zip.m_pRead = Update_ZipRead;
	zip.m_pIO_opaque = archive;
	ok = !_fseeki64 (archive, 0, SEEK_END) && mz_zip_reader_init (&zip, (mz_uint64)_ftelli64 (archive), 0);
	for (mz_uint i = 0; ok && i < mz_zip_reader_get_num_files (&zip); ++i)
	{
		mz_zip_archive_file_stat member;
		const char				*path;
		FILE					*out;
		if (Update_Cancelled () || !mz_zip_reader_file_stat (&zip, i, &member))
		{
			ok = false;
			break;
		}
		path = Update_InnerPath (member.m_filename);
		if (!path)
		{
			ok = false;
			break;
		}
		if (member.m_is_directory || !*path)
			continue;
		out = Update_CreateFile (folder, path, files);
		ok = out && mz_zip_reader_extract_to_callback (&zip, i, Update_ZipWrite, out, 0);
		if (out && fclose (out))
			ok = false;
	}
	mz_zip_reader_end (&zip);
	return ok;
}
#else
typedef struct
{
	const char	   *folder;
	update_files_t *files;
	byte			header[512];
	size_t			header_used;
	uint64_t		left, padding;
	FILE		   *out;
	char			long_name[1024]; /* from a GNU or pax record, for the next member */
	size_t			long_used;
	int				kind; /* of the member being read; 0 between members */
	mode_t			mode;
	qboolean		finished;
} update_tar_t;

static qboolean Update_TarNumber (const byte *field, size_t size, uint64_t *value)
{
	*value = 0;
	for (size_t i = 0; i < size && field[i] && field[i] != ' '; ++i)
	{
		if (field[i] < '0' || field[i] > '7')
			return false;
		*value = *value * 8 + (field[i] - '0');
	}
	return true;
}

/* "<length> path=<value>\n" records; the last path wins. */
static void Update_PaxPath (update_tar_t *tar)
{
	char  *p = tar->long_name, *end = p + tar->long_used, found[1024];
	found[0] = 0;
	while (p < end)
	{
		char	  *field;
		const long length = strtol (p, &field, 10);
		if (length <= 0 || length > end - p || *field != ' ')
			break;
		if (!strncmp (field + 1, "path=", 5) && p[length - 1] == '\n')
		{
			const size_t size = p + length - 1 - (field + 6);
			memcpy (found, field + 6, size);
			found[size] = 0;
		}
		p += length;
	}
	q_strlcpy (tar->long_name, found, sizeof (tar->long_name));
}

static qboolean Update_TarHeader (update_tar_t *tar)
{
	const byte *h = tar->header;
	char		name[1024], full[MAX_OSPATH];
	const char *path;
	uint64_t	size, mode, sum, actual = 0;

	for (int i = 0; i < 512; ++i)
		actual += i >= 148 && i < 156 ? ' ' : h[i];
	if (actual == 8 * ' ')
	{
		tar->finished = true;
		return true;
	}
	if (!Update_TarNumber (h + 148, 8, &sum) || sum != actual || !Update_TarNumber (h + 124, 12, &size) ||
		!Update_TarNumber (h + 100, 8, &mode) || size > UPDATE_MAX_PACKAGE)
		return false;
	tar->left = size;
	tar->padding = (512 - size % 512) % 512;
	tar->kind = h[156] ? h[156] : '0';
	if (tar->kind == 'L' || tar->kind == 'x')
	{
		tar->long_used = 0;
		return size < sizeof (tar->long_name);
	}
	if (tar->kind == 'g')
		return true;
	if (tar->long_name[0])
		q_strlcpy (name, tar->long_name, sizeof (name));
	else if (!memcmp (h + 257, "ustar", 6) && h[345])
		q_snprintf (name, sizeof (name), "%.155s/%.100s", (const char *)h + 345, (const char *)h);
	else
		q_snprintf (name, sizeof (name), "%.100s", (const char *)h);
	tar->long_name[0] = 0;
	while (name[0] && name[strlen (name) - 1] == '/')
		name[strlen (name) - 1] = 0;
	if (tar->kind == '5')
		return !strcmp (name, UPDATE_PACKAGE) || Update_InnerPath (name) != NULL;
	path = Update_InnerPath (name);
	if (tar->kind != '0' || !path || !*path)
		return false; /* links are never part of a package */
	tar->out = Update_CreateFile (tar->folder, path, tar->files);
	if (!tar->out || !Update_Join2 (full, sizeof (full), tar->folder, path))
		return false;
	return !fchmod (fileno (tar->out), mode & 0111 ? 0755 : 0644);
}

static qboolean Update_TarData (update_tar_t *tar, const byte *data, size_t size)
{
	while (size && !tar->finished)
	{
		size_t take;
		if (!tar->kind)
		{
			take = q_min (size, sizeof (tar->header) - tar->header_used);
			memcpy (tar->header + tar->header_used, data, take);
			tar->header_used += take;
			if (tar->header_used == sizeof (tar->header))
			{
				tar->header_used = 0;
				if (!Update_TarHeader (tar))
					return false;
			}
		}
		else if (tar->left)
		{
			take = (size_t)q_min ((uint64_t)size, tar->left);
			if (tar->out && fwrite (data, 1, take, tar->out) != take)
				return false;
			if (tar->kind == 'L' || tar->kind == 'x')
			{
				memcpy (tar->long_name + tar->long_used, data, take);
				tar->long_used += take;
				tar->long_name[tar->long_used] = 0;
			}
			tar->left -= take;
		}
		else
		{
			take = (size_t)q_min ((uint64_t)size, tar->padding);
			tar->padding -= take;
		}
		data += take;
		size -= take;
		if (tar->kind && !tar->left && tar->out)
		{
			FILE *out = tar->out;
			tar->out = NULL;
			if (fclose (out))
				return false;
		}
		if (tar->kind && !tar->left && !tar->padding)
		{
			if (tar->kind == 'x')
				Update_PaxPath (tar);
			tar->kind = 0;
		}
	}
	return true;
}

static qboolean Update_Unpack (FILE *archive, const char *folder, update_files_t *files)
{
	enum { CHUNK = 65536 };
	update_tar_t	   *tar = (update_tar_t *)calloc (1, sizeof (*tar));
	tinfl_decompressor *inflator = (tinfl_decompressor *)malloc (sizeof (*inflator));
	byte			   *in = (byte *)malloc (CHUNK + TINFL_LZ_DICT_SIZE), *window = in ? in + CHUNK : NULL;
	byte				header[10];
	size_t				at = 0, available = 0, position = 0;
	qboolean			ok = tar && inflator && in;

	rewind (archive);
	/* Fixed gzip header, then an optional file name; nothing else is used. */
	ok = ok && fread (header, 1, sizeof (header), archive) == sizeof (header) && header[0] == 0x1f && header[1] == 0x8b &&
		header[2] == 8 && !(header[3] & ~8);
	if (ok && (header[3] & 8))
		for (int c; (c = fgetc (archive)) != 0;)
			if (c == EOF)
			{
				ok = false;
				break;
			}
	if (ok)
	{
		tar->folder = folder;
		tar->files = files;
		tinfl_init (inflator);
	}
	while (ok && !tar->finished)
	{
		size_t		 used, produced = TINFL_LZ_DICT_SIZE - position;
		tinfl_status status;
		if (at == available)
		{
			at = 0;
			available = fread (in, 1, CHUNK, archive);
		}
		used = available - at;
		status = tinfl_decompress (inflator, in + at, &used, window, window + position, &produced,
			feof (archive) ? 0 : TINFL_FLAG_HAS_MORE_INPUT);
		at += used;
		ok = !Update_Cancelled () && status >= TINFL_STATUS_DONE && Update_TarData (tar, window + position, produced) &&
			(status != TINFL_STATUS_DONE || tar->finished) &&
			(status != TINFL_STATUS_NEEDS_MORE_INPUT || at < available || !feof (archive));
		position = (position + produced) & (TINFL_LZ_DICT_SIZE - 1);
	}
	if (tar && tar->out)
		fclose (tar->out);
	free (tar);
	free (inflator);
	free (in);
	return ok;
}
#endif

//============================================================================
// installing

/* Move the new files in and the old ones aside, or change nothing. */
static qboolean Update_Swap (const char *root, const char *fresh, const char *old, const update_files_t *files)
{
	char to[MAX_OSPATH], from[MAX_OSPATH], aside[MAX_OSPATH];
	int	 done = 0;

	for (; done < files->count; ++done)
	{
		const char *path = files->paths[done];
		qboolean	had;
		if (!Update_Join2 (to, sizeof (to), root, path) || !Update_Join2 (from, sizeof (from), fresh, path) ||
			!Update_Join2 (aside, sizeof (aside), old, path) || !Dir_CreateParents (to) || !Dir_CreateParents (aside))
			break;
		had = Dir_Exists (to);
		if (had && Sys_rename (to, aside))
			break;
		if (Sys_rename (from, to))
		{
			if (had)
				Sys_rename (aside, to);
			break;
		}
	}
	if (done == files->count)
		return true;
	while (done-- > 0)
	{
		Update_Join2 (to, sizeof (to), root, files->paths[done]);
		Update_Join2 (from, sizeof (from), fresh, files->paths[done]);
		Update_Join2 (aside, sizeof (aside), old, files->paths[done]);
		Sys_rename (to, from);
		if (Dir_Exists (aside))
			Sys_rename (aside, to);
	}
	return false;
}

#ifndef _WIN32
static qboolean Update_PointLink (const char *link, const char *program)
{
	char fresh[MAX_OSPATH];
	if ((size_t)q_snprintf (fresh, sizeof (fresh), "%s.new", link) >= sizeof (fresh))
		return false;
	unlink (fresh);
	if (!symlink (program, fresh) && !rename (fresh, link))
		return true;
	unlink (fresh);
	return false;
}

static const char *Update_SwitchLinks (const update_target_t *target, const update_release_t *release, const char *fresh)
{
	char version[MAX_OSPATH], runtime[MAX_OSPATH], program[MAX_OSPATH], name[48];
	char previous[countof (target->links)][MAX_OSPATH];

	q_snprintf (name, sizeof (name), "%s%s", release->revision[0] ? "" : "v", release->revision[0] ? release->revision : release->version);
	if (!Update_Join2 (version, sizeof (version), target->versions, name) ||
		!Update_Join2 (runtime, sizeof (runtime), version, target->leaf) ||
		!Update_Join2 (program, sizeof (program), runtime, UPDATE_PROGRAM))
		return "The game folder's path is too long";
	/* A folder with this name is complete: it only ever appears by renaming. */
	if (Sys_FileType (program) != FS_ENT_FILE)
	{
		if (Sys_FileType (version) != FS_ENT_DIRECTORY && !Dir_Create (version))
			return "The new version could not be stored";
		if (!Dir_Move (fresh, runtime))
			return "The new version could not be stored";
	}
	/* The start script uses only one of the links, so all move or none does. */
	for (int i = 0; i < target->num_links; ++i)
	{
		const ssize_t length = readlink (target->links[i], previous[i], sizeof (previous[i]) - 1);
		const qboolean known = length > 0 && (size_t)length < sizeof (previous[i]) - 1;
		if (known)
			previous[i][length] = 0;
		if (known && Update_PointLink (target->links[i], program))
			continue;
		while (i-- > 0)
			Update_PointLink (target->links[i], previous[i]);
		return "The game folder could not be switched to the new version";
	}
	return NULL;
}
#endif

static const char *Update_Apply (const update_release_t *release, char *error, size_t error_size)
{
	update_target_t *target = &update.target;
	update_files_t	*files = (update_files_t *)calloc (1, sizeof (*files));
	update_output_t	 output;
	char			 work[MAX_OSPATH], archive[MAX_OSPATH], fresh[MAX_OSPATH], old[MAX_OSPATH], program[MAX_OSPATH];
	const char		*failure = Update_FindTarget (update.game_folder, target), *base;
	byte			 digest[32];
	char			 hex[65];
	uint64_t		 space;
	qboolean		 replaced = false;

	memset (&output, 0, sizeof (output));
	if (failure || !files)
	{
		free (files);
		return failure ? failure : "Out of memory";
	}
	base = target->num_links ? target->versions : target->root;
	if (!Update_Join2 (work, sizeof (work), base, UPDATE_FOLDER) || !Update_Join2 (archive, sizeof (archive), work, "package") ||
		!Update_Join2 (fresh, sizeof (fresh), work, "new") || !Update_Join2 (old, sizeof (old), work, "old") ||
		!Update_Join2 (program, sizeof (program), fresh, UPDATE_PROGRAM))
	{
		free (files);
		return "The game folder's path is too long";
	}
	if (Dir_Exists (work) && !Dir_RemoveTree (work))
	{
		free (files);
		return "Files of an earlier update are still in use; restart the game first";
	}
	if (Dir_FreeSpace (base, &space) && space < release->size * 4)
	{
		free (files);
		return "Not enough free disk space";
	}
	QS_SHA256Init (&output.sha);
	output.file = Dir_CreateParents (archive) ? Sys_fopen (archive, "w+b") : NULL;
	if (!output.file)
		failure = "The download could not be stored";
	else if (!Update_Fetch (release->url, &output, error, error_size))
		failure = error;
	else
	{
		QS_SHA256Final (&output.sha, digest);
		for (int i = 0; i < 32; ++i)
			q_snprintf (hex + i * 2, 3, "%02x", digest[i]);
		if (output.total != release->size || strcmp (hex, release->sha256))
			failure = "The download is damaged; try again";
		else if (fflush (output.file))
			failure = "The download could not be stored";
	}
	if (!failure)
	{
		Update_SetState (GAME_UPDATE_INSTALLING, "Unpacking...");
		if (!Dir_Create (fresh) || !Update_Unpack (output.file, fresh, files) || Sys_FileType (program) != FS_ENT_FILE)
			failure = "The package could not be unpacked";
	}
	if (output.file)
		fclose (output.file);
	if (!failure && !Update_Cancelled ())
	{
		Update_SetState (GAME_UPDATE_INSTALLING, "Installing...");
#ifndef _WIN32
		if (target->num_links)
			failure = Update_SwitchLinks (target, release, fresh);
		else
#endif
		if (!Update_Swap (target->root, fresh, old, files))
			failure = "The game's files could not be replaced; nothing was changed";
		else
			replaced = true;
	}
	/* Replaced files may be in use until the restart; the next start deletes them. */
	if (!replaced)
		Dir_RemoveTree (work);
	else
		Sys_remove (archive);
	Update_FreeFiles (files);
	free (files);
	return failure;
}

static int Update_Thread (void *unused)
{
	update_release_t release = update.release;
	const qboolean	 install = update.install;
	char			 error[200] = "";

	(void)unused;
	if (!release.version[0] || !install)
	{
		update_output_t output;
		memset (&output, 0, sizeof (output));
		if (!Update_Fetch (update.api, &output, error, sizeof (error)) || !output.text || !Update_ParseRelease (output.text, &release))
		{
			free (output.text);
			Update_SetState (Update_Cancelled () ? GAME_UPDATE_IDLE : GAME_UPDATE_ERROR, error[0] ? error : "GitHub's answer was not understood");
			goto done;
		}
		free (output.text);
		SDL_LockMutex (update.mutex);
		update.release = release;
		q_strlcpy (update.info.latest, release.version, sizeof (update.info.latest));
		SDL_UnlockMutex (update.mutex);
	}
	if (GameUpdate_CompareVersions (release.version, QSVR_VERSION) <= 0)
		Update_SetState (GAME_UPDATE_CURRENT, "This is the latest version");
	else if (!release.url[0])
		Update_SetState (GAME_UPDATE_ERROR, "This release has no package for this system");
	else if (!install)
		Update_SetState (GAME_UPDATE_AVAILABLE, "");
	else
	{
		const char *failure;
		SDL_LockMutex (update.mutex);
		update.info.bytes_done = 0;
		update.info.bytes_total = release.size;
		SDL_UnlockMutex (update.mutex);
		Update_SetState (GAME_UPDATE_DOWNLOADING, "");
		failure = Update_Apply (&release, error, sizeof (error));
		if (Update_Cancelled ())
			Update_SetState (GAME_UPDATE_AVAILABLE, "");
		else if (failure)
			Update_SetState (GAME_UPDATE_ERROR, failure);
		else
			Update_SetState (GAME_UPDATE_READY, "Restart the game to use it");
	}
done:
	Update_AtomicSet (&update.running, 0);
	return 0;
}

static void Update_Start (qboolean install)
{
	if (!update.mutex || Update_AtomicGet (&update.running) || update.info.state == GAME_UPDATE_READY)
		return;
	Update_Join ();
	update.install = install;
	update.checked = realtime;
	Update_AtomicSet (&update.cancel, 0);
	Update_AtomicSet (&update.running, 1);
	Update_SetState (GAME_UPDATE_CHECKING, "Asking GitHub...");
	update.thread = SDL_CreateThread (Update_Thread, "game update", NULL);
	if (!update.thread)
	{
		Update_AtomicSet (&update.running, 0);
		Update_SetState (GAME_UPDATE_ERROR, "Could not start the check");
	}
}

void GameUpdate_Check (qboolean force)
{
	if (force || update.info.state == GAME_UPDATE_IDLE || realtime - update.checked > UPDATE_RECHECK)
		Update_Start (false);
}

void GameUpdate_Install (void)
{
	Update_Start (true);
}

#else

void GameUpdate_Check (qboolean force)
{
	(void)force;
	if (update.mutex)
		Update_SetState (GAME_UPDATE_ERROR, "This build cannot update itself");
}

void GameUpdate_Install (void)
{
	GameUpdate_Check (true);
}

#endif

void GameUpdate_Cancel (void)
{
	Update_AtomicSet (&update.cancel, 1);
}

static void GameUpdate_f (void)
{
	static const char *const states[] = {"not checked", "checking", "up to date", "update available", "downloading", "installing",
		"installed, restart the game", "failed"};
	const char *action = Cmd_Argv (1);
	game_update_info_t info;

	if (!q_strcasecmp (action, "check"))
		GameUpdate_Check (true);
	else if (!q_strcasecmp (action, "install"))
		GameUpdate_Install ();
	else if (!q_strcasecmp (action, "restart"))
		GameUpdate_Restart (Cmd_Argc () > 2 ? Cmd_Argv (2) : NULL);
	GameUpdate_GetInfo (&info);
	Con_Printf ("Quakespasm VR %s, latest %s: %s%s%s\n", QSVR_VERSION, info.latest[0] ? info.latest : "unknown",
		states[info.state], info.message[0] ? ". " : "", info.message);
	if (Cmd_Argc () < 2)
		Con_Printf ("game_update <check|install|restart>\n");
}

void GameUpdate_Init (void)
{
	const int test = COM_CheckParm ("-update_url");

	Cvar_RegisterVariable (&cl_updatecheck);
	Cmd_AddCommand ("game_update", GameUpdate_f);
	update.mutex = SDL_CreateMutex ();
	q_strlcpy (update.game_folder, com_basedir, sizeof (update.game_folder));
	update.test_server = test && test + 1 < com_argc;
	q_strlcpy (update.api, update.test_server ? com_argv[test + 1] : UPDATE_API, sizeof (update.api));
#if defined(USE_CURL) && defined(UPDATE_PACKAGE)
	{
		/* What the previous version left behind when it was replaced. */
		char work[MAX_OSPATH];
		if (!Update_FindTarget (update.game_folder, &update.target) &&
			Update_Join2 (work, sizeof (work), update.target.num_links ? update.target.versions : update.target.root, UPDATE_FOLDER) &&
			Dir_Exists (work))
			Dir_RemoveTree (work);
	}
#endif
}

void GameUpdate_Shutdown (void)
{
	GameUpdate_Cancel ();
	Update_Join ();
}

//============================================================================
// restarting

#ifdef _WIN32
/* Quote one argument the way the C runtime splits them. */
static void Update_QuoteArgument (char *line, size_t size, const char *argument)
{
	size_t used = strlen (line), slashes = 0;
#define PUT(c)                    \
	do                            \
	{                             \
		if (used + 1 < size)      \
			line[used++] = (c);   \
	} while (0)
	if (used)
		PUT (' ');
	PUT ('"');
	for (; *argument; ++argument)
	{
		if (*argument == '\\')
			++slashes;
		else
		{
			if (*argument == '"')
				for (++slashes; slashes; --slashes)
					PUT ('\\');
			slashes = 0;
		}
		PUT (*argument);
	}
	while (slashes--)
		PUT ('\\');
	PUT ('"');
	line[used] = 0;
#undef PUT
}
#endif

void GameUpdate_Restart (const char *server)
{
	static char *arguments[MAX_NUM_ARGVS + 4];
	static char	 program[MAX_OSPATH], address[MAX_OSPATH];
	int			 count = 1;

	if (server && *server && !COM_IsSafeServerAddress (server))
		server = NULL;
	if (server)
		q_strlcpy (address, server, sizeof (address));
	if (!Update_ProgramPath (program, sizeof (program)))
		return;
	for (int i = 1; i < host_parms->argc && count < MAX_NUM_ARGVS; ++i)
	{
		char *argument = host_parms->argv[i];
		if (!argument || !*argument)
			continue;
		/* Start where the player wants to be, not where this session began. */
		if (!q_strcasecmp (argument, "+connect") || !q_strcasecmp (argument, "+map") || !q_strcasecmp (argument, "+load"))
		{
			while (i + 1 < host_parms->argc && host_parms->argv[i + 1] && host_parms->argv[i + 1][0] != '+' &&
				host_parms->argv[i + 1][0] != '-')
				++i;
			continue;
		}
		arguments[count++] = argument;
	}
	if (server)
	{
		arguments[count++] = "+connect";
		arguments[count++] = address;
	}
	arguments[count] = NULL;

#if !defined(_WIN32) && defined(UPDATE_PROGRAM)
	{
		/* The start script sets the library path of the version it finds. */
		char script[MAX_OSPATH];
		q_snprintf (script, sizeof (script), "%s/quakespasm-openvr",
			update.target.num_links ? update.game_folder : update.target.root);
		if (Sys_FileType (script) == FS_ENT_FILE && !access (script, X_OK))
			q_strlcpy (program, script, sizeof (program));
	}
#endif
	CL_Disconnect ();
	Host_ShutdownServer (false);
	Host_Shutdown ();
#ifdef _WIN32
	{
		static char			line[32768];
		static wchar_t		wide_line[32768], wide_program[MAX_OSPATH];
		STARTUPINFOW		startup;
		PROCESS_INFORMATION process;
		memset (&startup, 0, sizeof (startup));
		startup.cb = sizeof (startup);
		line[0] = 0;
		arguments[0] = program;
		for (int i = 0; i < count; ++i)
			Update_QuoteArgument (line, sizeof (line), arguments[i]);
		if (MultiByteToWideChar (CP_UTF8, 0, program, -1, wide_program, countof (wide_program)) &&
			MultiByteToWideChar (CP_UTF8, 0, line, -1, wide_line, countof (wide_line)) &&
			CreateProcessW (wide_program, wide_line, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process))
		{
			CloseHandle (process.hThread);
			CloseHandle (process.hProcess);
		}
	}
#else
	arguments[0] = program;
	execv (program, arguments);
#endif
	exit (0);
}
