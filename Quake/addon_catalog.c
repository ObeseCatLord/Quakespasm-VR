/*
 * Based on Ironwail's add-on catalogue design: content.json, a background
 * libcurl transfer, temporary-file install, and a caller-driven workflow.
 * Unlike the original implementation, this module does not fetch at startup,
 * bounds all input, and rejects unsafe install paths.
 *
 * Two sources are merged into one list, as in upstream vkQuake:
 *  - KEX (content.json): one PACK per entry, installed as <gamedir>/pak0.pak.
 *    These transfers follow no redirects.
 *  - Q1Tools (moddownloads.json): zip archives, optionally split into parts,
 *    with SHA-256 digests. They are hosted as GitHub release assets, which
 *    redirect (HTTPS only), then are verified, extracted into a staging folder
 *    and moved into place without replacing an existing folder.
 * When both sources name the same gamedir, the Q1Tools entry is kept.
 */
#include "quakedef.h"
#include "addon_catalog.h"
#include "json.h"
#include "q_ctype.h"

#include <math.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef USE_CURL
#include <curl/curl.h>
#include "miniz.h"
#include <errno.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif
#endif

#ifdef USE_SDL3
typedef SDL_AtomicInt addon_atomic_t;
#define AddonAtomicGet SDL_GetAtomicInt
#define AddonAtomicSet SDL_SetAtomicInt
#define AddonAtomicAdd SDL_AddAtomicInt
#else
typedef SDL_atomic_t addon_atomic_t;
#define AddonAtomicGet SDL_AtomicGet
#define AddonAtomicSet SDL_AtomicSet
#define AddonAtomicAdd SDL_AtomicAdd
#endif

#define ADDON_DEFAULT_URL	"https://kexquake.s3.amazonaws.com"
#define ADDON_MANIFEST	"content.json"
#define ADDON_Q1TOOLS_MANIFEST_URL	"https://q1tools.github.io/mods/moddownloads.json"
#define ADDON_MAX_MANIFEST	(4 * 1024 * 1024)
#define ADDON_MAX_PACKAGE	(512 * 1024 * 1024)
/* Q1Tools archives: joined download, extracted bytes and member count. */
#define ADDON_MAX_ARCHIVE	((uint64_t)8 << 30)
#define ADDON_MAX_EXTRACTED	((uint64_t)16 << 30)
#define ADDON_MAX_ZIP_FILES	100000
#define ADDON_MAX_PAK_FILES	2048

static cvar_t cl_addon_catalog_url = {"cl_addon_catalog_url", ADDON_DEFAULT_URL, CVAR_ARCHIVE};
/* Heap-allocated in AddonCatalog_Init; ADDON_CATALOG_MAX_ENTRIES long. */
static addon_catalog_entry_t *addon_entries;
static int addon_count;
static SDL_Thread *addon_refresh_thread;
static SDL_Thread *addon_install_thread;
static SDL_Mutex *addon_mutex;
static addon_atomic_t addon_operation_id;
static addon_atomic_t addon_cancelled_operation;
static addon_atomic_t addon_state;
static addon_atomic_t addon_progress;
static unsigned int addon_operation_sequence;
static unsigned int addon_install_committing_operation;
static char addon_message[160];
static char addon_message_snapshot[160];
static addon_catalog_entry_t addon_entry_snapshot;
#ifdef USE_CURL
static char addon_base_url[MAX_OSPATH];
#endif

static void AddonCatalog_SetMessage (const char *message)
{
	SDL_LockMutex (addon_mutex);
	q_strlcpy (addon_message, message, sizeof(addon_message));
	SDL_UnlockMutex (addon_mutex);
}

#ifdef USE_CURL
static unsigned int AddonCatalog_NextOperationId (void)
{
	return addon_operation_sequence >= INT_MAX ? 1 : addon_operation_sequence + 1;
}

static qboolean AddonCatalog_IsCancelled (unsigned int operation_id)
{
	return operation_id != 0 &&
		AddonAtomicGet (&addon_cancelled_operation) == (int)operation_id;
}

static void AddonCatalog_SetOperationResultLocked (unsigned int operation_id,
	addon_catalog_state_t state, const char *message, const char *cancel_message)
{
	if (AddonAtomicGet (&addon_operation_id) != (int)operation_id)
		return;
	if (AddonCatalog_IsCancelled (operation_id))
	{
		state = ADDON_CATALOG_ERROR;
		message = cancel_message;
	}
	q_strlcpy (addon_message, message, sizeof(addon_message));
	AddonAtomicSet (&addon_state, state);
}

static void AddonCatalog_FinishOperation (unsigned int operation_id,
	addon_catalog_state_t state, const char *message, const char *cancel_message)
{
	SDL_LockMutex (addon_mutex);
	AddonCatalog_SetOperationResultLocked (operation_id, state, message, cancel_message);
	SDL_UnlockMutex (addon_mutex);
}

static void AddonCatalog_FinishInstallOperation (unsigned int operation_id,
	addon_catalog_state_t state, const char *message)
{
	SDL_LockMutex (addon_mutex);
	AddonCatalog_SetOperationResultLocked (operation_id, state, message, "Add-on download cancelled");
	if (addon_install_committing_operation == operation_id)
		addon_install_committing_operation = 0;
	SDL_UnlockMutex (addon_mutex);
}

#endif

static qboolean AddonCatalog_ApprovedStringEqual (const char *current,
	const char *expected, size_t field_size)
{
	const char *current_end = (const char *)memchr (current, '\0', field_size);
	const char *expected_end = (const char *)memchr (expected, '\0', field_size);
	size_t current_length, expected_length;

	if (!current_end || !expected_end)
		return false;
	current_length = (size_t)(current_end - current);
	expected_length = (size_t)(expected_end - expected);
	return current_length == expected_length &&
		memcmp (current, expected, current_length) == 0;
}

static qboolean AddonCatalog_PartsMatchApproved (const addon_catalog_entry_t *current,
	const addon_catalog_entry_t *expected)
{
	int i;

	if (current->num_parts != expected->num_parts || current->num_parts < 0 ||
		current->num_parts > ADDON_CATALOG_MAX_PARTS)
		return false;
	for (i = 0; i < current->num_parts; i++)
		if (!AddonCatalog_ApprovedStringEqual (current->parts[i].url,
				expected->parts[i].url, sizeof (current->parts[i].url)) ||
			!AddonCatalog_ApprovedStringEqual (current->parts[i].sha256,
				expected->parts[i].sha256, sizeof (current->parts[i].sha256)))
			return false;
	return true;
}

qboolean AddonCatalog_EntryMatchesApproved (const addon_catalog_entry_t *current,
	const addon_catalog_entry_t *expected)
{
	return current && expected &&
		current->source == expected->source &&
		current->zip == expected->zip &&
		AddonCatalog_PartsMatchApproved (current, expected) &&
		AddonCatalog_ApprovedStringEqual (current->sha256, expected->sha256,
			sizeof (current->sha256)) &&
		AddonCatalog_ApprovedStringEqual (current->size_text, expected->size_text,
			sizeof (current->size_text)) &&
		AddonCatalog_ApprovedStringEqual (current->gamedir, expected->gamedir,
			sizeof (current->gamedir)) &&
		AddonCatalog_ApprovedStringEqual (current->name, expected->name,
			sizeof (current->name)) &&
		AddonCatalog_ApprovedStringEqual (current->author, expected->author,
			sizeof (current->author)) &&
		AddonCatalog_ApprovedStringEqual (current->description, expected->description,
			sizeof (current->description)) &&
		AddonCatalog_ApprovedStringEqual (current->download, expected->download,
			sizeof (current->download)) &&
		current->size == expected->size &&
		current->verified == expected->verified;
}

#ifdef USE_CURL
static qboolean AddonCatalog_IsSafeGameDir (const char *name)
{
	const unsigned char *p;

	if (!name || !*name || strlen(name) >= sizeof(addon_entries[0].gamedir) ||
		!q_strcasecmp(name, GAMENAME) || !strcmp(name, ".") || strstr(name, ".."))
		return false;
	for (p = (const unsigned char *)name; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			(*p >= '0' && *p <= '9') || *p == '_' || *p == '-'))
			return false;
	/* Windows device names cannot be directories there. */
	{
		static const char *const reserved[] = {"CON", "PRN", "AUX", "NUL",
			"COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
			"LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
		for (size_t i = 0; i < sizeof (reserved) / sizeof (reserved[0]); i++)
			if (!q_strcasecmp(name, reserved[i]))
				return false;
	}
	return true;
}

static qboolean AddonCatalog_IsSafeDownload (const char *path)
{
	const unsigned char *p;

	if (!path || !*path || strlen(path) >= sizeof(addon_entries[0].download) ||
		path[0] == '/' || path[0] == '\\' || strstr(path, "..") ||
		strstr(path, "//") || strchr(path, '\\') || strchr(path, ':') ||
		strchr(path, '?') || strchr(path, '#'))
		return false;
	for (p = (const unsigned char *)path; *p; p++)
		if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
			(*p >= '0' && *p <= '9') || *p == '_' || *p == '-' ||
			*p == '.' || *p == '/'))
			return false;
	return true;
}

static qboolean AddonCatalog_IsSafeBaseURL (const char *url, char *out, size_t outsize)
{
	size_t len;

	if (!url || q_strncasecmp(url, "https://", 8) || strchr(url, '?') || strchr(url, '#'))
		return false;
	if (q_strlcpy (out, url, outsize) >= outsize)
		return false;
	len = strlen(out);
	while (len && out[len - 1] == '/')
		out[--len] = 0;
	return len > 8;
}

static const char *AddonCatalog_InstallRoot (void)
{
	return COM_GetWriteRoot();
}

/* Upstream's Addons_Dir rules: Q1Tools install dirs may contain dots
 * (eod3.0, rm1.2), but never lead or end with one or name a device. */
static qboolean AddonCatalog_IsSafeZipGameDir (const char *name)
{
	static const char *const reserved[] = {"CON", "PRN", "AUX", "NUL",
		"COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
		"LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"};
	char stem[8];
	size_t len, i;

	if (!name || !COM_IsSafeGameDirName (name))
		return false;
	len = strlen (name);
	if (len >= sizeof (addon_entries[0].gamedir) || name[0] == '.' || name[len - 1] == '.' ||
		!q_strcasecmp (name, GAMENAME) || !q_strcasecmp (name, "rerelease"))
		return false;
	for (i = 0; i < sizeof (stem) - 1 && name[i] && name[i] != '.'; i++)
		stem[i] = name[i];
	stem[i] = 0;
	for (i = 0; i < sizeof (reserved) / sizeof (reserved[0]); i++)
		if (!q_strcasecmp (stem, reserved[i]))
			return false;
	return true;
}

static qboolean AddonCatalog_IsSafeURL (const char *url)
{
	const unsigned char *p;

	if (!url || q_strncasecmp (url, "https://", 8) || !url[8] ||
		strlen (url) >= ADDON_CATALOG_URL_SIZE)
		return false;
	for (p = (const unsigned char *)url; *p; p++)
		if (*p <= 32 || *p >= 127 || *p == '"' || *p == '\\' || *p == '<' || *p == '>')
			return false;
	return true;
}

/* Digests are optional; a present digest must be 64 hex digits. */
static qboolean AddonCatalog_CopyHash (const char *hash, char *out)
{
	int i;

	out[0] = 0;
	if (!hash || !*hash)
		return true;
	if (strlen (hash) != ADDON_CATALOG_SHA256_SIZE - 1)
		return false;
	for (i = 0; i < ADDON_CATALOG_SHA256_SIZE - 1; i++)
	{
		if (!strchr ("0123456789abcdefABCDEF", hash[i]))
			return false;
		out[i] = (char)q_tolower ((unsigned char)hash[i]);
	}
	out[i] = 0;
	return true;
}

/* "306 MB" -> bytes, for progress display only. */
static int AddonCatalog_ParseSize (const char *text)
{
	double value, scale = 1.0;
	char *end;

	if (!text)
		return 0;
	value = strtod (text, &end);
	if (end == text || !(value > 0.0) || value > 1.0e15)
		return 0;
	while (*end == ' ')
		end++;
	if (*end == 'k' || *end == 'K')
		scale = 1024.0;
	else if (*end == 'm' || *end == 'M')
		scale = 1024.0 * 1024.0;
	else if (*end == 'g' || *end == 'G')
		scale = 1024.0 * 1024.0 * 1024.0;
	value *= scale;
	return value >= (double)INT_MAX ? INT_MAX : (int)value;
}

static qboolean AddonCatalog_HasGameDir (const addon_catalog_entry_t *entries, int count,
	const char *gamedir)
{
	int i;

	for (i = 0; i < count; i++)
		if (!q_strcasecmp (entries[i].gamedir, gamedir))
			return true;
	return false;
}

/* The official index advertises stale lengths for these exact PACK revisions.
 * Keep strict lengths for every other entry, including alternate catalogues. */
static int AddonCatalog_KEXSize (const char *url, const char *download, int declared)
{
	static const struct { const char *download; int declared, actual; } lengths[] = {
		{"addons/eod/pak0.pak", 176058368, 176055623},
		{"addons/eoe/pak0.pak", 232312832, 232311145},
		{"addons/moon/pak0.pak", 6438912, 6435371},
		{"addons/vestige/pak0.pak", 63012864, 63011548},
	};

	if (!strcmp (url, ADDON_DEFAULT_URL))
		for (size_t i = 0; i < countof (lengths); ++i)
			if (declared == lengths[i].declared && !strcmp (download, lengths[i].download))
				return lengths[i].actual;
	return declared;
}

/* Returns the number of safe entries; appends those whose gamedir is new. */
static int AddonCatalog_ParseKEX (json_t *json, const char *url,
	addon_catalog_entry_t *parsed, int *count)
{
	const jsonentry_t *addons, *entry;
	int valid = 0;

	addons = JSON_Find (json->root, "addons", JSON_ARRAY);
	if (!addons)
		return 0;

	for (entry = addons->firstchild; entry && *count < ADDON_CATALOG_MAX_ENTRIES; entry = entry->next)
	{
		const char *gamedir, *download, *name, *author, *description;
		const double *size;
		addon_catalog_entry_t *item;

		if (entry->type != JSON_OBJECT)
			continue;
		gamedir = JSON_FindString (entry, "gamedir");
		download = JSON_FindString (entry, "download");
		if (!AddonCatalog_IsSafeGameDir(gamedir) || !AddonCatalog_IsSafeDownload(download))
			continue;
		size = JSON_FindNumber (entry, "size");
		if (!size || *size <= 0.0 || *size > ADDON_MAX_PACKAGE || *size != floor(*size))
			continue;
		valid++;
		if (AddonCatalog_HasGameDir (parsed, *count, gamedir))
			continue;

		item = &parsed[*count];
		memset (item, 0, sizeof(*item));
		name = JSON_FindString (entry, "name");
		author = JSON_FindString (entry, "author");
		description = JSON_FindString (JSON_Find(entry, "description", JSON_OBJECT), "en");
		q_strlcpy (item->gamedir, gamedir, sizeof(item->gamedir));
		q_strlcpy (item->download, download, sizeof(item->download));
		q_strlcpy (item->name, name && *name ? name : gamedir, sizeof(item->name));
		q_strlcpy (item->author, author ? author : "", sizeof(item->author));
		q_strlcpy (item->description, description ? description : "", sizeof(item->description));
		item->size = AddonCatalog_KEXSize (url, download, (int)*size);
		/* Ironwail's current schema has no verifiable digest field. */
		item->verified = false;
		item->source = ADDON_CATALOG_SOURCE_KEX;
		item->zip = false;
		(*count)++;
	}
	return valid;
}

static qboolean AddonCatalog_AddPart (addon_catalog_entry_t *item, const jsonentry_t *part)
{
	addon_catalog_part_t *out;
	const char *url;

	if (!part || part->type != JSON_OBJECT || item->num_parts >= ADDON_CATALOG_MAX_PARTS)
		return false;
	url = JSON_FindString (part, "url");
	if (!AddonCatalog_IsSafeURL (url))
		return false;
	out = &item->parts[item->num_parts];
	q_strlcpy (out->url, url, sizeof (out->url));
	if (!AddonCatalog_CopyHash (JSON_FindString (part, "sha256"), out->sha256))
		return false;
	item->num_parts++;
	return true;
}

static int AddonCatalog_ParseQ1Tools (json_t *json, addon_catalog_entry_t *parsed, int *count)
{
	const jsonentry_t *mods, *entry, *parts, *part;
	int valid = 0;

	mods = JSON_Find (json->root, "mods", JSON_ARRAY);
	if (!mods)
		return 0;

	for (entry = mods->firstchild; entry && *count < ADDON_CATALOG_MAX_ENTRIES; entry = entry->next)
	{
		const char *gamedir, *title, *author, *description, *size;
		addon_catalog_entry_t *item;
		qboolean ok, all_parts_hashed;
		int i;

		if (entry->type != JSON_OBJECT)
			continue;
		gamedir = JSON_FindString (entry, "install_dir");
		title = JSON_FindString (entry, "title");
		if (!AddonCatalog_IsSafeZipGameDir (gamedir) || !title || !*title)
			continue;

		item = &parsed[*count];
		memset (item, 0, sizeof (*item));
		parts = JSON_Find (entry, "parts", JSON_ARRAY);
		if (parts)
		{
			ok = parts->firstchild != NULL &&
				AddonCatalog_CopyHash (JSON_FindString (entry, "sha256"), item->sha256);
			for (part = parts->firstchild; ok && part; part = part->next)
				ok = AddonCatalog_AddPart (item, part);
		}
		else
			ok = AddonCatalog_AddPart (item, JSON_Find (entry, "asset", JSON_OBJECT));
		if (!ok || item->num_parts <= 0)
			continue;
		valid++;
		/* Q1Tools entries win on a shared gamedir: FindGameDir and
		 * the approval flow address entries by gamedir alone. */
		if (AddonCatalog_HasGameDir (parsed, *count, gamedir))
			continue;

		author = JSON_FindString (entry, "author");
		description = JSON_FindString (entry, "description");
		size = JSON_FindString (entry, "size");
		q_strlcpy (item->gamedir, gamedir, sizeof (item->gamedir));
		q_strlcpy (item->name, title, sizeof (item->name));
		q_strlcpy (item->author, author ? author : "", sizeof (item->author));
		q_strlcpy (item->description, description ? description : "", sizeof (item->description));
		q_strlcpy (item->size_text, size ? size : "", sizeof (item->size_text));
		item->size = AddonCatalog_ParseSize (size);
		item->source = ADDON_CATALOG_SOURCE_Q1TOOLS;
		item->zip = true;
		all_parts_hashed = true;
		for (i = 0; i < item->num_parts; i++)
			if (!item->parts[i].sha256[0])
				all_parts_hashed = false;
		item->verified = item->sha256[0] || all_parts_hashed;
		(*count)++;
	}
	return valid;
}

typedef struct addon_buffer_s
{
	byte	*data;
	size_t	size;
	size_t	limit;
	unsigned int operation_id;
} addon_buffer_t;

static size_t AddonCatalog_WriteMemory (void *data, size_t size, size_t count, void *userdata)
{
	addon_buffer_t *buffer = (addon_buffer_t *)userdata;
	size_t bytes;
	byte *grown;

	if (AddonCatalog_IsCancelled(buffer->operation_id) || !size || count > SIZE_MAX / size)
		return 0;
	bytes = size * count;
	if (buffer->size > buffer->limit || bytes > buffer->limit - buffer->size)
		return 0;
	grown = (byte *)realloc(buffer->data, buffer->size + bytes + 1);
	if (!grown)
		return 0;
	buffer->data = grown;
	memcpy(buffer->data + buffer->size, data, bytes);
	buffer->size += bytes;
	buffer->data[buffer->size] = 0;
	return bytes;
}

typedef struct addon_transfer_s
{
	unsigned int operation_id;
	curl_off_t *dltotal;
} addon_transfer_t;

static int AddonCatalog_ProgressCallback (void *unused, curl_off_t dltotal,
	curl_off_t dlnow, curl_off_t ultotal, curl_off_t ulnow)
{
	const addon_transfer_t *transfer = (const addon_transfer_t *)unused;
	(void)dlnow; (void)ultotal; (void)ulnow;
	if (transfer->dltotal && dltotal > 0)
		*transfer->dltotal = dltotal;
	return AddonCatalog_IsCancelled (transfer->operation_id) ? 1 : 0;
}

/* follow_redirects is for Q1Tools archives only (GitHub release assets
 * redirect to a CDN); those are bounded by size and verified by digest.
 * KEX transfers keep their original no-redirect, 180 s limit. */
static qboolean AddonCatalog_Download (const char *url,
	size_t (*writefn)(void *, size_t, size_t, void *), void *userdata,
	unsigned int operation_id, qboolean follow_redirects, curl_off_t *dltotal,
	long *http_status, const char **error)
{
	CURL *curl;
	CURLcode result;
	addon_transfer_t transfer;

	*http_status = 0;
	*error = NULL;
	transfer.operation_id = operation_id;
	transfer.dltotal = dltotal;
	curl = curl_easy_init ();
	if (!curl)
	{
		*error = "curl initialization failed";
		return false;
	}
	curl_easy_setopt (curl, CURLOPT_URL, url);
	curl_easy_setopt (curl, CURLOPT_WRITEFUNCTION, writefn);
	curl_easy_setopt (curl, CURLOPT_WRITEDATA, userdata);
#if LIBCURL_VERSION_NUM >= 0x075500
	curl_easy_setopt (curl, CURLOPT_PROTOCOLS_STR, "https");
	curl_easy_setopt (curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
	curl_easy_setopt (curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
	curl_easy_setopt (curl, CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif
	if (follow_redirects)
	{
		curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 1L);
		curl_easy_setopt (curl, CURLOPT_MAXREDIRS, 5L);
		curl_easy_setopt (curl, CURLOPT_USERAGENT, "vkQuake");
	}
	else
		curl_easy_setopt (curl, CURLOPT_FOLLOWLOCATION, 0L);
	curl_easy_setopt (curl, CURLOPT_SSL_VERIFYPEER, 1L);
	curl_easy_setopt (curl, CURLOPT_SSL_VERIFYHOST, 2L);
	curl_easy_setopt (curl, CURLOPT_CONNECTTIMEOUT, 15L);
	if (follow_redirects)
	{
		/* Archives can be gigabytes: stall detection, not a total limit. */
		curl_easy_setopt (curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
		curl_easy_setopt (curl, CURLOPT_LOW_SPEED_TIME, 30L);
	}
	else
		curl_easy_setopt (curl, CURLOPT_TIMEOUT, 180L);
	curl_easy_setopt (curl, CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt (curl, CURLOPT_XFERINFOFUNCTION, AddonCatalog_ProgressCallback);
	curl_easy_setopt (curl, CURLOPT_XFERINFODATA, &transfer);
	result = curl_easy_perform (curl);
	curl_easy_getinfo (curl, CURLINFO_RESPONSE_CODE, http_status);
	if (result != CURLE_OK)
		*error = curl_easy_strerror(result);
	curl_easy_cleanup (curl);
	return result == CURLE_OK && *http_status == 200 &&
		!AddonCatalog_IsCancelled (operation_id);
}

typedef struct addon_refresh_s
{
	unsigned int operation_id;
	char base_url[MAX_OSPATH];
} addon_refresh_t;

static json_t *AddonCatalog_FetchManifest (const char *url, unsigned int operation_id,
	char *failure, size_t failure_size)
{
	addon_buffer_t buffer;
	long status;
	const char *error;
	json_t *json;

	memset (&buffer, 0, sizeof(buffer));
	buffer.limit = ADDON_MAX_MANIFEST;
	buffer.operation_id = operation_id;
	if (!AddonCatalog_Download(url, AddonCatalog_WriteMemory, &buffer, operation_id,
		false, NULL, &status, &error))
	{
		if (error)
			q_strlcpy (failure, error, failure_size);
		else
			q_snprintf (failure, failure_size, "HTTP status %ld", status);
		free(buffer.data);
		return NULL;
	}
	json = buffer.data ? JSON_Parse ((const char *)buffer.data) : NULL;
	free(buffer.data);
	if (!json)
		q_strlcpy (failure, "invalid manifest", failure_size);
	return json;
}

static int AddonCatalog_RefreshThread (void *unused)
{
	char base[MAX_OSPATH], url[MAX_OSPATH], kex_error[64], q1_error[64], message[160];
	addon_refresh_t *job = (addon_refresh_t *)unused;
	unsigned int operation_id = job->operation_id;
	addon_catalog_entry_t *parsed;
	int count = 0;
	json_t *json;

	q_strlcpy (base, job->base_url, sizeof(base));
	free (job);
	kex_error[0] = q1_error[0] = 0;
	parsed = (addon_catalog_entry_t *)calloc (ADDON_CATALOG_MAX_ENTRIES, sizeof (*parsed));
	if (!parsed)
	{
		AddonCatalog_FinishOperation (operation_id, ADDON_CATALOG_ERROR,
			"Could not allocate catalogue", "Catalogue refresh cancelled");
		return 1;
	}

	/* Q1Tools first: its SHA-256-verified archives win when both sources
	 * name the same gamedir. A failed source never discards the other's. */
	json = AddonCatalog_FetchManifest (ADDON_Q1TOOLS_MANIFEST_URL, operation_id,
		q1_error, sizeof (q1_error));
	if (json)
	{
		if (!AddonCatalog_ParseQ1Tools (json, parsed, &count))
			q_strlcpy (q1_error, "no safe mods", sizeof (q1_error));
		JSON_Free (json);
	}

	/* KEX adds the add-ons Q1Tools does not list. */
	if (!AddonCatalog_IsCancelled (operation_id))
	{
		if (!base[0] || q_snprintf (url, sizeof (url), "%s/%s", base, ADDON_MANIFEST) >= sizeof (url))
			q_strlcpy (kex_error, "invalid HTTPS catalogue URL", sizeof (kex_error));
		else if ((json = AddonCatalog_FetchManifest (url, operation_id, kex_error, sizeof (kex_error))) != NULL)
		{
			if (!AddonCatalog_ParseKEX (json, base, parsed, &count))
				q_strlcpy (kex_error, "no safe add-ons", sizeof (kex_error));
			JSON_Free (json);
		}
	}

	if (!count)
	{
		q_snprintf (message, sizeof (message), "Catalogue has no safe add-ons (KEX: %s; Q1Tools: %s)",
			kex_error[0] ? kex_error : "empty", q1_error[0] ? q1_error : "empty");
		AddonCatalog_FinishOperation (operation_id, ADDON_CATALOG_ERROR, message,
			"Catalogue refresh cancelled");
		free (parsed);
		return 1;
	}
	if (kex_error[0])
		q_snprintf (message, sizeof (message), "%d add-ons available (KEX unavailable: %s)", count, kex_error);
	else if (q1_error[0])
		q_snprintf (message, sizeof (message), "%d add-ons available (Q1Tools unavailable: %s)", count, q1_error);
	else
		q_snprintf (message, sizeof (message), "%d add-ons available", count);

	SDL_LockMutex (addon_mutex);
	if (AddonAtomicGet (&addon_operation_id) != (int)operation_id ||
		AddonCatalog_IsCancelled (operation_id))
	{
		SDL_UnlockMutex (addon_mutex);
		AddonCatalog_FinishOperation (operation_id, ADDON_CATALOG_ERROR,
			"Catalogue refresh cancelled", "Catalogue refresh cancelled");
		free (parsed);
		return 1;
	}
	memcpy (addon_entries, parsed, sizeof(parsed[0]) * count);
	addon_count = count;
	q_strlcpy (addon_message, message, sizeof(addon_message));
	AddonAtomicSet (&addon_state, ADDON_CATALOG_READY);
	SDL_UnlockMutex (addon_mutex);
	free (parsed);
	return 0;
}

typedef struct addon_install_s
{
	addon_catalog_entry_t entry;
	char base_url[MAX_OSPATH];
	char install_root[MAX_OSPATH];
	unsigned int operation_id;
} addon_install_t;

typedef struct addon_file_output_s
{
	FILE *file;
	unsigned int operation_id;
} addon_file_output_t;

static size_t AddonCatalog_WriteFile (void *data, size_t size, size_t count, void *userdata)
{
	addon_file_output_t *output = (addon_file_output_t *)userdata;
	int progress;
	size_t bytes;

	if (AddonCatalog_IsCancelled (output->operation_id) || !size || count > SIZE_MAX / size)
		return 0;
	bytes = size * count;
	progress = AddonAtomicGet (&addon_progress);
	if (progress < 0 || progress > ADDON_MAX_PACKAGE ||
		bytes > ADDON_MAX_PACKAGE - (size_t)progress)
		return 0;
	bytes = fwrite (data, 1, bytes, output->file);
	AddonAtomicAdd (&addon_progress, (int)bytes);
	return bytes;
}

/* ---- Q1Tools archive install (ported from upstream vkQuake addons.c) ---- */

static void AddonCatalog_SetOperationMessage (unsigned int operation_id, const char *message)
{
	SDL_LockMutex (addon_mutex);
	if (AddonAtomicGet (&addon_operation_id) == (int)operation_id &&
		!AddonCatalog_IsCancelled (operation_id))
		q_strlcpy (addon_message, message, sizeof(addon_message));
	SDL_UnlockMutex (addon_mutex);
}

/* Archive member paths: relative, portable components only. */
static qboolean AddonCatalog_PathComponent (const char *name, size_t len)
{
	char stem[16];
	size_t i = 0, j;

	if (!len || len > 255 || name[len - 1] == '.' || name[len - 1] == ' ')
		return false;
#ifdef _WIN32
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, name, (int)len, NULL, 0))
		return false;
#endif
	for (j = 0; j < len; j++)
		if ((unsigned char)name[j] < 32 || strchr ("\\/:*?\"<>|;", name[j]))
			return false;
	while (i < len && i < sizeof (stem) - 1 && name[i] != '.')
	{
		stem[i] = name[i];
		i++;
	}
	stem[i] = 0;
	if (!q_strcasecmp (stem, "con") || !q_strcasecmp (stem, "prn") ||
		!q_strcasecmp (stem, "aux") || !q_strcasecmp (stem, "nul"))
		return false;
	if (i == 4 && (!q_strncasecmp (stem, "com", 3) || !q_strncasecmp (stem, "lpt", 3)) &&
		stem[3] >= '0' && stem[3] <= '9')
		return false;
	return true;
}

static qboolean AddonCatalog_IsSafeArchivePath (const char *path)
{
	const char *p = path;
	int depth = 0;

	if (!*p || strlen (p) >= MAX_OSPATH)
		return false;
	while (*p)
	{
		const char *end = strchr (p, '/');
		size_t len = end ? (size_t)(end - p) : strlen (p);
		if (++depth > 32 || !AddonCatalog_PathComponent (p, len))
			return false;
		p += len;
		if (*p)
			p++;
	}
	return true;
}

/* Refuse links/reparse points rather than following them out of the stage. */
static qboolean AddonCatalog_IsLink (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	DWORD attributes;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)))
		return true;
	attributes = GetFileAttributesW (wide);
	return attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
#else
	struct stat st;
	return lstat (path, &st) || (!S_ISREG (st.st_mode) && !S_ISDIR (st.st_mode));
#endif
}

/* Include dangling links and inaccessible paths in the existence check. */
static qboolean AddonCatalog_Exists (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	DWORD error;
	if (!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)))
		return true;
	if (GetFileAttributesW (wide) != INVALID_FILE_ATTRIBUTES)
		return true;
	error = GetLastError ();
	return error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND;
#else
	struct stat st;
	return lstat (path, &st) == 0 || errno != ENOENT;
#endif
}

static qboolean AddonCatalog_Mkdir (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) &&
		CreateDirectoryW (wide, NULL);
#else
	return mkdir (path, 0777) == 0;
#endif
}

static qboolean AddonCatalog_Rmdir (const char *path)
{
#ifdef _WIN32
	wchar_t wide[MAX_OSPATH];
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, path, -1, wide, countof (wide)) &&
		RemoveDirectoryW (wide);
#else
	return rmdir (path) == 0;
#endif
}

/* Publish a complete directory without replacing an existing destination. */
static qboolean AddonCatalog_MoveDir (const char *from, const char *to)
{
#ifdef _WIN32
	wchar_t source[MAX_OSPATH], destination[MAX_OSPATH];
#endif
	if (AddonCatalog_Exists (to))
		return false;
#ifdef _WIN32
	return MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, from, -1, source, countof (source)) &&
		MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, to, -1, destination, countof (destination)) &&
		MoveFileExW (source, destination, 0);
#else
	return rename (from, to) == 0;
#endif
}

/* An unreadable directory must fail rather than look empty. */
typedef qboolean (*addon_visit_t) (const char *name, const char *path, qboolean directory, void *context);
static qboolean AddonCatalog_Visit (const char *path, addon_visit_t visit, void *context)
{
	qboolean ok = true;
	char child[MAX_OSPATH];
	qboolean directory;
#ifdef _WIN32
	char pattern[MAX_OSPATH], name[MAX_OSPATH];
	wchar_t wide[MAX_OSPATH];
	WIN32_FIND_DATAW data;
	HANDLE handle;

	if ((size_t)q_snprintf (pattern, sizeof (pattern), "%s/*", path) >= sizeof (pattern) ||
		!MultiByteToWideChar (CP_UTF8, MB_ERR_INVALID_CHARS, pattern, -1, wide, countof (wide)))
		return false;
	handle = FindFirstFileW (wide, &data);
	if (handle == INVALID_HANDLE_VALUE)
		return GetLastError () == ERROR_FILE_NOT_FOUND && Sys_FileType (path) == FS_ENT_DIRECTORY;
	do
	{
		if (!WideCharToMultiByte (CP_UTF8, 0, data.cFileName, -1, name, sizeof (name), NULL, NULL))
		{
			ok = false;
			break;
		}
		directory = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
	struct stat st;
	struct dirent *entry;
	const char *name;
	DIR *handle = opendir (path);

	if (!handle)
		return false;
	for (;;)
	{
		errno = 0;
		entry = readdir (handle);
		if (!entry)
		{
			ok = errno == 0;
			break;
		}
		name = entry->d_name;
#endif
		if (!strcmp (name, ".") || !strcmp (name, ".."))
			continue;
		if ((size_t)q_snprintf (child, sizeof (child), "%s/%s", path, name) >= sizeof (child))
		{
			ok = false;
			break;
		}
#ifndef _WIN32
		if (lstat (child, &st))
		{
			ok = false;
			break;
		}
		directory = S_ISDIR (st.st_mode);
#endif
		if (!visit (name, child, directory, context))
		{
			ok = false;
			break;
		}
#ifdef _WIN32
	} while (FindNextFileW (handle, &data));
	if (ok)
		ok = GetLastError () == ERROR_NO_MORE_FILES;
	FindClose (handle);
#else
	}
	closedir (handle);
#endif
	return ok;
}

static qboolean AddonCatalog_RemoveTree (const char *path);
static qboolean AddonCatalog_RemoveEntry (const char *name, const char *path, qboolean directory, void *context)
{
	(void)name; (void)context;
	if (AddonCatalog_IsLink (path))
		return false;
	return directory ? AddonCatalog_RemoveTree (path) : Sys_remove (path) == 0;
}

/* Only ever applied to this operation's own staging directory. */
static qboolean AddonCatalog_RemoveTree (const char *path)
{
	return !AddonCatalog_IsLink (path) &&
		AddonCatalog_Visit (path, AddonCatalog_RemoveEntry, NULL) &&
		AddonCatalog_Rmdir (path);
}

/* SHA-256, applied to each part and to the joined archive when supplied. */
static uint32_t AddonCatalog_Rotate (uint32_t x, int n)
{
	return (x >> n) | (x << (32 - n));
}

static void AddonCatalog_SHA256Block (uint32_t h[8], const byte block[64])
{
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
	uint32_t w[64], a, b, c, d, e, f, g, z, t1, t2, x, y;
	int i;

	for (i = 0; i < 16; i++)
		w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
			((uint32_t)block[i * 4 + 2] << 8) | block[i * 4 + 3];
	for (i = 16; i < 64; i++)
	{
		x = w[i - 15];
		y = w[i - 2];
		w[i] = w[i - 16] + (AddonCatalog_Rotate (x, 7) ^ AddonCatalog_Rotate (x, 18) ^ (x >> 3)) + w[i - 7] +
			(AddonCatalog_Rotate (y, 17) ^ AddonCatalog_Rotate (y, 19) ^ (y >> 10));
	}
	a = h[0]; b = h[1]; c = h[2]; d = h[3]; e = h[4]; f = h[5]; g = h[6]; z = h[7];
	for (i = 0; i < 64; i++)
	{
		t1 = z + (AddonCatalog_Rotate (e, 6) ^ AddonCatalog_Rotate (e, 11) ^ AddonCatalog_Rotate (e, 25)) +
			((e & f) ^ (~e & g)) + k[i] + w[i];
		t2 = (AddonCatalog_Rotate (a, 2) ^ AddonCatalog_Rotate (a, 13) ^ AddonCatalog_Rotate (a, 22)) +
			((a & b) ^ (a & c) ^ (b & c));
		z = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	h[0] += a; h[1] += b; h[2] += c; h[3] += d;
	h[4] += e; h[5] += f; h[6] += g; h[7] += z;
}

/* Hash [start, start + length) of file; true when expected is empty. */
static qboolean AddonCatalog_VerifyRange (FILE *file, uint64_t start, uint64_t length,
	const char *expected, unsigned int operation_id)
{
	uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
	byte *buffer, tail[128];
	uint64_t remaining = length, bits = length * 8;
	size_t size, i, padded;
	char hash[ADDON_CATALOG_SHA256_SIZE];
	qboolean ok = false;

	if (!expected || !*expected)
		return true;
	if (fflush (file) || Sys_fseek (file, (qfileofs_t)start, SEEK_SET))
		return false;
	buffer = (byte *)malloc (65536);
	if (!buffer)
		return false;
	memset (tail, 0, sizeof (tail));
	while (remaining >= 64)
	{
		size = (size_t)q_min ((uint64_t)65536, remaining & ~(uint64_t)63);
		if (AddonCatalog_IsCancelled (operation_id) || fread (buffer, 1, size, file) != size)
			goto done;
		for (i = 0; i < size; i += 64)
			AddonCatalog_SHA256Block (h, buffer + i);
		remaining -= size;
	}
	if (fread (tail, 1, (size_t)remaining, file) != remaining)
		goto done;
	tail[remaining] = 0x80;
	padded = remaining < 56 ? 64 : 128;
	for (i = 0; i < 8; i++)
		tail[padded - 1 - i] = (byte)(bits >> (8 * i));
	AddonCatalog_SHA256Block (h, tail);
	if (padded == 128)
		AddonCatalog_SHA256Block (h, tail + 64);
	for (i = 0; i < 8; i++)
		q_snprintf (hash + i * 8, 9, "%08x", h[i]);
	ok = !q_strcasecmp (hash, expected) && Sys_fseek (file, 0, SEEK_END) == 0;
done:
	free (buffer);
	return ok;
}

typedef struct addon_zip_output_s
{
	FILE *file;
	unsigned int operation_id;
	uint64_t offset;	/* bytes of earlier parts */
	uint64_t received;	/* bytes of the current part */
	curl_off_t part_total;
	int part_index, part_count;
	int display_size;
} addon_zip_output_t;

static size_t AddonCatalog_WriteZip (void *data, size_t size, size_t count, void *userdata)
{
	addon_zip_output_t *output = (addon_zip_output_t *)userdata;
	size_t bytes;
	double fraction;

	if (AddonCatalog_IsCancelled (output->operation_id) || !size || count > SIZE_MAX / size)
		return 0;
	bytes = size * count;
	if (output->offset + output->received > ADDON_MAX_ARCHIVE ||
		(uint64_t)bytes > ADDON_MAX_ARCHIVE - (output->offset + output->received))
		return 0;
	if (fwrite (data, 1, bytes, output->file) != bytes)
		return 0;
	output->received += bytes;
	/* Report progress in units of the entry's estimated size, which is what
	 * the menus divide by; the catalogue size string is only approximate. */
	fraction = output->part_total > 0 ?
		q_min (1.0, (double)output->received / (double)output->part_total) : 0.0;
	fraction = (output->part_index + fraction) / q_max (1, output->part_count);
	AddonAtomicSet (&addon_progress, (int)(fraction * output->display_size));
	return bytes;
}

typedef struct addon_zip_writer_s
{
	FILE *file;
	unsigned int operation_id;
} addon_zip_writer_t;

static size_t AddonCatalog_ZipRead (void *opaque, mz_uint64 offset, void *buffer, size_t size)
{
	FILE *file = (FILE *)opaque;
	return Sys_fseek (file, (qfileofs_t)offset, SEEK_SET) ? 0 : fread (buffer, 1, size, file);
}

static size_t AddonCatalog_ZipWrite (void *opaque, mz_uint64 offset, const void *buffer, size_t size)
{
	addon_zip_writer_t *writer = (addon_zip_writer_t *)opaque;
	(void)offset;
	if (AddonCatalog_IsCancelled (writer->operation_id))
		return 0;
	return fwrite (buffer, 1, size, writer->file);
}

static qboolean AddonCatalog_Extract (FILE *file, const char *target, unsigned int operation_id)
{
	mz_zip_archive zip;
	mz_zip_archive_file_stat member;
	addon_zip_writer_t writer;
	uint64_t total = 0;
	qboolean ok = false, extracted;
	char path[MAX_OSPATH];
	mz_uint count, i;

	memset (&zip, 0, sizeof (zip));
	zip.m_pRead = AddonCatalog_ZipRead;
	zip.m_pIO_opaque = file;
	if (!mz_zip_reader_init (&zip, (mz_uint64)Sys_filelength (file), 0))
		return false;
	count = mz_zip_reader_get_num_files (&zip);
	if (count > ADDON_MAX_ZIP_FILES)
		goto done;
	for (i = 0; i < count; i++)
	{
		if (AddonCatalog_IsCancelled (operation_id) ||
			!mz_zip_reader_file_stat (&zip, i, &member) ||
			mz_zip_reader_get_filename (&zip, i, NULL, 0) > sizeof (member.m_filename) ||
			!AddonCatalog_IsSafeArchivePath (member.m_filename) || member.m_is_encrypted ||
			((member.m_external_attr >> 16) & 0170000) == 0120000 ||
			member.m_uncomp_size > ADDON_MAX_EXTRACTED - total)
			goto done;
		total += member.m_uncomp_size;
		if (member.m_is_directory)
			continue;
		if (!member.m_is_supported ||
			(size_t)q_snprintf (path, sizeof (path), "%s/%s", target, member.m_filename) >= sizeof (path))
			goto done;
		/* Exclusive create: duplicate or case-colliding members fail. */
		writer.file = Sys_fopen (path, "wbx");
		writer.operation_id = operation_id;
		if (!writer.file)
			goto done;
		extracted = mz_zip_reader_extract_to_callback (&zip, i, AddonCatalog_ZipWrite, &writer, 0);
		if (fclose (writer.file))
			extracted = false;
		if (!extracted)
			goto done;
	}
	ok = true;
done:
	mz_zip_reader_end (&zip);
	return ok;
}

typedef struct addon_find_game_s
{
	char *result;
	size_t size;
	int depth;
	int count;
} addon_find_game_t;

static int AddonCatalog_FindGameDirIn (const char *path, char *result, size_t size, int depth);
static qboolean AddonCatalog_FindGameDirVisit (const char *name, const char *path,
	qboolean directory, void *context)
{
	addon_find_game_t *find = (addon_find_game_t *)context;
	if (directory && name[0] != '.' && strcmp (name, "__MACOSX"))
		find->count += AddonCatalog_FindGameDirIn (path, find->result, find->size, find->depth - 1);
	return true;
}

/* Archives may contain loose game files, a named game directory, or a
 * wrapper directory. Select a unique game root; never merge several mods. */
static int AddonCatalog_FindGameDirIn (const char *path, char *result, size_t size, int depth)
{
	addon_find_game_t find;

	if (COM_IsPlayableGameDir (path))
	{
		q_strlcpy (result, path, size);
		return 1;
	}
	if (!depth)
		return 0;
	find.result = result;
	find.size = size;
	find.depth = depth;
	find.count = 0;
	if (!AddonCatalog_Visit (path, AddonCatalog_FindGameDirVisit, &find))
		return -1000;
	return find.count;
}

static uint32_t AddonCatalog_ReadLE32 (const byte *data)
{
	return (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

/* The engine's pack loader treats malformed packs as fatal: validate every
 * pak*.pak the mod folder will mount before publishing it. */
static qboolean AddonCatalog_CheckPak (const char *name, const char *path,
	qboolean directory, void *context)
{
	const unsigned int *operation_id = (const unsigned int *)context;
	byte header[12], entry[64];
	qfilesize_t size;
	uint32_t offset, length, position, bytes, i;
	qboolean ok;
	FILE *file;

	if (directory || q_strncasecmp (name, "pak", 3) || q_strcasecmp (COM_FileGetExtension (name), "pak"))
		return true;
	if (AddonCatalog_IsLink (path))
		return false;
	file = Sys_fopen (path, "rb");
	if (!file)
		return false;
	size = Sys_filelength (file);
	ok = size >= (qfilesize_t)sizeof (header) && fread (header, 1, sizeof (header), file) == sizeof (header) &&
		!memcmp (header, "PACK", 4);
	if (ok)
	{
		offset = AddonCatalog_ReadLE32 (header + 4);
		length = AddonCatalog_ReadLE32 (header + 8);
		ok = offset >= sizeof (header) && offset <= INT32_MAX && length % sizeof (entry) == 0 &&
			length / sizeof (entry) <= ADDON_MAX_PAK_FILES && (uint64_t)offset + length <= (uint64_t)size &&
			!Sys_fseek (file, offset, SEEK_SET);
		for (i = 0; ok && i < length / sizeof (entry); i++)
		{
			ok = !AddonCatalog_IsCancelled (*operation_id) && fread (entry, 1, sizeof (entry), file) == sizeof (entry);
			if (ok)
			{
				position = AddonCatalog_ReadLE32 (entry + 56);
				bytes = AddonCatalog_ReadLE32 (entry + 60);
				ok = memchr (entry, 0, 56) && position <= INT32_MAX && bytes <= INT32_MAX &&
					(uint64_t)position + bytes <= (uint64_t)size;
			}
		}
	}
	fclose (file);
	return ok;
}

/* Also run the engine's own checks on the numbered packs it will mount. */
static qboolean AddonCatalog_EnginePacksValid (const char *game)
{
	char path[MAX_OSPATH];
	qfilesize_t size;
	FILE *file;

	if ((size_t)q_snprintf (path, sizeof (path), "%s/pak0.pak", game) >= sizeof (path))
		return false;
	file = Sys_fopen (path, "rb");
	if (file)
	{
		size = Sys_filelength (file);
		fclose (file);
		if (size <= 0 || size > INT_MAX || !COM_ValidateAddonPackFile (path, (int)size))
			return false;
	}
	return COM_ValidateAddonPackSequence (game);
}

static int AddonCatalog_InstallZipThread (addon_install_t *job)
{
	char stage[MAX_OSPATH], archive[MAX_OSPATH], extracted[MAX_OSPATH], game[MAX_OSPATH];
	char destination[MAX_OSPATH], failure_text[160];
	const unsigned int operation_id = job->operation_id;
	const char *failure = "Add-on install failed";
	const char *error = NULL;
	addon_zip_output_t output;
	qboolean stage_created = false, exists;
	FILE *file = NULL;
	long status = 0;
	int i;

	memset (&output, 0, sizeof (output));
	stage[0] = 0;
	if (job->entry.num_parts <= 0 || job->entry.num_parts > ADDON_CATALOG_MAX_PARTS ||
		!AddonCatalog_IsSafeZipGameDir (job->entry.gamedir) ||
		(size_t)q_snprintf (destination, sizeof (destination), "%s/%s",
			job->install_root, job->entry.gamedir) >= sizeof (destination))
	{
		failure = "Unsafe add-on install path";
		goto fail;
	}
	/* No updates in place: an existing folder is never replaced. */
	if (AddonCatalog_Exists (destination))
	{
		failure = "Install folder already exists; move it aside before downloading";
		goto fail;
	}
	/* Stage inside the install root so the final move is a same-volume rename. */
	for (i = 0; i < 100 && !stage_created; i++)
	{
		if ((size_t)q_snprintf (stage, sizeof (stage), "%s/.addon-stage-%llx-%d", job->install_root,
				(unsigned long long)SDL_GetPerformanceCounter (), i) >= sizeof (stage))
			break;
		stage_created = AddonCatalog_Mkdir (stage);
	}
	if (!stage_created ||
		(size_t)q_snprintf (archive, sizeof (archive), "%s/download.zip", stage) >= sizeof (archive) ||
		(size_t)q_snprintf (extracted, sizeof (extracted), "%s/files", stage) >= sizeof (extracted))
	{
		failure = "Could not create add-on staging folder";
		goto fail;
	}
	file = Sys_fopen (archive, "w+b");
	if (!file)
	{
		failure = "Could not create add-on temporary file";
		goto fail;
	}

	output.file = file;
	output.operation_id = operation_id;
	output.part_count = job->entry.num_parts;
	output.display_size = job->entry.size;
	AddonAtomicSet (&addon_progress, 0);
	for (i = 0; i < job->entry.num_parts; i++)
	{
		output.part_index = i;
		output.received = 0;
		output.part_total = 0;
		if (!AddonCatalog_Download (job->entry.parts[i].url, AddonCatalog_WriteZip, &output,
				operation_id, true, &output.part_total, &status, &error))
		{
			if (error)
				q_snprintf (failure_text, sizeof (failure_text), "Add-on download failed: %s", error);
			else
				q_snprintf (failure_text, sizeof (failure_text), "Add-on download failed (HTTP %ld)", status);
			failure = failure_text;
			goto fail;
		}
		if (!output.received ||
			!AddonCatalog_VerifyRange (file, output.offset, output.received,
				job->entry.parts[i].sha256, operation_id))
		{
			failure = "Download checksum mismatch";
			goto fail;
		}
		output.offset += output.received;
	}
	if (!AddonCatalog_VerifyRange (file, 0, output.offset, job->entry.sha256, operation_id))
	{
		failure = "Download checksum mismatch";
		goto fail;
	}
	AddonAtomicSet (&addon_progress, job->entry.size);
	AddonCatalog_SetOperationMessage (operation_id, "Extracting add-on...");
	if (fflush (file) || !AddonCatalog_Mkdir (extracted) ||
		!AddonCatalog_Extract (file, extracted, operation_id))
	{
		failure = "Could not extract ZIP (invalid paths, data, or insufficient disk space)";
		goto fail;
	}
	fclose (file);
	file = NULL;
	Sys_remove (archive);
	if (AddonCatalog_FindGameDirIn (extracted, game, sizeof (game), 3) != 1)
	{
		failure = "Archive does not contain a single mod folder";
		goto fail;
	}
	if (!AddonCatalog_Visit (game, AddonCatalog_CheckPak, &job->operation_id) ||
		!AddonCatalog_EnginePacksValid (game))
	{
		failure = "Invalid or unsupported PAK in download";
		goto fail;
	}
	/* The Mods list shows descript.ion's first line as the display name. */
	if ((size_t)q_snprintf (archive, sizeof (archive), "%s/descript.ion", game) < sizeof (archive) &&
		!AddonCatalog_Exists (archive))
	{
		file = Sys_fopen (archive, "wbx");
		if (file)
		{
			fprintf (file, "%s\n", job->entry.name);
			fclose (file);
			file = NULL;
		}
	}

	/* Commit point: after this marker, CancelOperation ignores this operation. */
	SDL_LockMutex (addon_mutex);
	if (AddonAtomicGet (&addon_operation_id) != (int)operation_id ||
		AddonCatalog_IsCancelled (operation_id))
	{
		SDL_UnlockMutex (addon_mutex);
		failure = "Add-on install cancelled";
		goto fail;
	}
	addon_install_committing_operation = operation_id;
	SDL_UnlockMutex (addon_mutex);

	if (!AddonCatalog_MoveDir (game, destination))
	{
		exists = COM_IsPlayableGameDir (destination);
		AddonCatalog_RemoveTree (stage);
		AddonCatalog_FinishInstallOperation (operation_id, exists ? ADDON_CATALOG_READY : ADDON_CATALOG_ERROR,
			exists ? "Add-on is already installed" : "Could not finalize add-on install");
		free (job);
		return exists ? 0 : 1;
	}
	AddonCatalog_RemoveTree (stage);
	AddonCatalog_FinishInstallOperation (operation_id, ADDON_CATALOG_READY,
		"Add-on installed; select it from Mods");
	free (job);
	return 0;

fail:
	if (file)
		fclose (file);
	if (stage_created)
		AddonCatalog_RemoveTree (stage);
	AddonCatalog_FinishOperation (operation_id, ADDON_CATALOG_ERROR, failure,
		"Add-on download cancelled");
	free (job);
	return 1;
}

static int AddonCatalog_InstallThread (void *userdata)
{
	addon_install_t *job = (addon_install_t *)userdata;
	char base[MAX_OSPATH], url[MAX_OSPATH], dir[MAX_OSPATH], tmp[MAX_OSPATH], final[MAX_OSPATH];
	FILE *file;
	addon_file_output_t output;
	long status;
	const char *error;
	qboolean ok;
	qboolean final_exists;

	if (job->entry.zip)
		return AddonCatalog_InstallZipThread (job);
	q_strlcpy(base, job->base_url, sizeof(base));
	if (!base[0] || q_snprintf(url, sizeof(url), "%s/%s", base, job->entry.download) >= sizeof(url) ||
		q_snprintf(dir, sizeof(dir), "%s/%s", job->install_root, job->entry.gamedir) >= sizeof(dir) ||
		q_snprintf(tmp, sizeof(tmp), "%s/pak0.catalog.tmp", dir) >= sizeof(tmp) ||
		q_snprintf(final, sizeof(final), "%s/pak0.pak", dir) >= sizeof(final))
	{
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"Unsafe add-on install path", "Add-on download cancelled");
		free(job);
		return 1;
	}
	/* Sys_fopen preserves UTF-8 paths on Windows and creates parent folders. */
	file = Sys_fopen(tmp, "wb");
	if (!file)
	{
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"Could not create add-on temporary file", "Add-on download cancelled");
		free(job);
		return 1;
	}
	output.file = file;
	output.operation_id = job->operation_id;
	AddonAtomicSet (&addon_progress, 0);
	ok = AddonCatalog_Download (url, AddonCatalog_WriteFile, &output,
		job->operation_id, false, NULL, &status, &error);
	if (fclose(file) != 0)
		ok = false;
	if (!ok || AddonCatalog_IsCancelled (job->operation_id) ||
		AddonAtomicGet (&addon_progress) != job->entry.size)
	{
		Sys_remove (tmp);
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			error ? error : "Add-on download failed size check", "Add-on download cancelled");
		free(job);
		return 1;
	}
	if (!COM_ValidateAddonPackFile (tmp, job->entry.size))
	{
		Sys_remove (tmp);
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"Downloaded add-on is not a valid Quake PACK file", "Add-on download cancelled");
		free(job);
		return 1;
	}
	final_exists = (Sys_FileType (final) & FS_ENT_FILE) != 0;
	if (!final_exists && !COM_ValidateAddonPackSequence (dir))
	{
		Sys_remove (tmp);
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"An existing add-on pack is invalid", "Add-on download cancelled");
		free(job);
		return 1;
	}

	/* Commit point: after this marker, CancelOperation ignores this operation.
	 * Complete cleanup or rename outside the UI mutex before publishing a result.
	 */
	SDL_LockMutex (addon_mutex);
	if (AddonAtomicGet (&addon_operation_id) != (int)job->operation_id ||
		AddonCatalog_IsCancelled (job->operation_id))
	{
		SDL_UnlockMutex (addon_mutex);
		Sys_remove (tmp);
		AddonCatalog_FinishOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"Add-on install cancelled", "Add-on download cancelled");
		free(job);
		return 1;
	}
	addon_install_committing_operation = job->operation_id;
	SDL_UnlockMutex (addon_mutex);

	if (final_exists)
	{
		Sys_remove (tmp);
		AddonCatalog_FinishInstallOperation (job->operation_id, ADDON_CATALOG_READY,
			"Add-on is already installed");
		free(job);
		return 0;
	}

	if (Sys_rename (tmp, final) != 0)
	{
		Sys_remove (tmp);
		AddonCatalog_FinishInstallOperation (job->operation_id, ADDON_CATALOG_ERROR,
			"Could not finalize add-on install");
		free(job);
		return 1;
	}
	AddonCatalog_FinishInstallOperation (job->operation_id, ADDON_CATALOG_READY,
		"Add-on installed; select it from Mods");
	free(job);
	return 0;
}
#endif /* USE_CURL */

#ifdef USE_CURL
/* Developer-only console access, used for headless testing. */
static void AddonCatalog_List_f (void)
{
	int i;

	if (!developer.value)
	{
		Con_Printf ("addon_list requires developer 1\n");
		return;
	}
	Con_Printf ("%s\n", AddonCatalog_Message ());
	SDL_LockMutex (addon_mutex);
	for (i = 0; i < addon_count; i++)
		Con_Printf ("%3d %-7s %-16s %-10s %s%s %s\n", i,
			AddonCatalog_SourceName (addon_entries[i].source), addon_entries[i].gamedir,
			addon_entries[i].size_text[0] ? addon_entries[i].size_text : va ("%d", addon_entries[i].size),
			addon_entries[i].verified ? "verified" : "unverified",
			AddonCatalog_InstalledGameDir (&addon_entries[i]) ? " installed" : "", addon_entries[i].name);
	SDL_UnlockMutex (addon_mutex);
}

static void AddonCatalog_Install_f (void)
{
	addon_catalog_entry_t entry;
	int index;

	if (!developer.value || Cmd_Argc () != 2)
	{
		Con_Printf ("addon_install <gamedir> (requires developer 1)\n");
		return;
	}
	index = AddonCatalog_FindGameDir (Cmd_Argv (1), &entry);
	if (index < 0)
	{
		Con_Printf ("addon_install: %s is not in the catalogue\n", Cmd_Argv (1));
		return;
	}
	if (AddonCatalog_InstalledGameDir (&entry))
	{
		Con_Printf ("Add-on is already installed\n");
		return;
	}
	AddonCatalog_StartInstall (index, true);
	Con_Printf ("%s\n", AddonCatalog_Message ());
}
#endif

void AddonCatalog_Init (void)
{
	addon_entries = (addon_catalog_entry_t *)calloc (ADDON_CATALOG_MAX_ENTRIES, sizeof (*addon_entries));
	if (!addon_entries)
		return;
	addon_count = 0;
	addon_mutex = SDL_CreateMutex ();
	if (!addon_mutex)
		return;
	addon_operation_sequence = 0;
	addon_install_committing_operation = 0;
	AddonAtomicSet (&addon_operation_id, 0);
	AddonAtomicSet (&addon_cancelled_operation, 0);
	AddonAtomicSet (&addon_progress, 0);
	Cvar_RegisterVariable (&cl_addon_catalog_url);
	Cmd_AddCommand ("addon_refresh", AddonCatalog_Refresh);
	Cmd_AddCommand ("addon_cancel", AddonCatalog_Cancel);
#ifdef USE_CURL
	Cmd_AddCommand ("addon_list", AddonCatalog_List_f);
	Cmd_AddCommand ("addon_install", AddonCatalog_Install_f);
	curl_global_init (CURL_GLOBAL_DEFAULT);
	AddonAtomicSet(&addon_state, ADDON_CATALOG_IDLE);
	AddonCatalog_SetMessage("Catalogue ready to refresh");
#else
	AddonAtomicSet(&addon_state, ADDON_CATALOG_UNAVAILABLE);
	AddonCatalog_SetMessage("Catalogue downloads disabled in this build");
#endif
}

void AddonCatalog_Shutdown (void)
{
	AddonCatalog_Cancel ();
	if (addon_refresh_thread)
		SDL_WaitThread(addon_refresh_thread, NULL);
	if (addon_install_thread)
		SDL_WaitThread(addon_install_thread, NULL);
	addon_refresh_thread = addon_install_thread = NULL;
#ifdef USE_CURL
	curl_global_cleanup ();
#endif
	if (addon_mutex)
		SDL_DestroyMutex(addon_mutex);
	addon_mutex = NULL;
	addon_count = 0;
	free (addon_entries);
	addon_entries = NULL;
}

void AddonCatalog_Poll (void)
{
	addon_catalog_state_t state = (addon_catalog_state_t)AddonAtomicGet(&addon_state);
	if (addon_refresh_thread && state != ADDON_CATALOG_REFRESHING)
	{
		SDL_WaitThread(addon_refresh_thread, NULL);
		addon_refresh_thread = NULL;
	}
	if (addon_install_thread && state != ADDON_CATALOG_INSTALLING)
	{
		SDL_WaitThread(addon_install_thread, NULL);
		addon_install_thread = NULL;
		if (state == ADDON_CATALOG_READY)
			Modlist_Init ();
	}
}

void AddonCatalog_Refresh (void)
{
#ifdef USE_CURL
	char base[MAX_OSPATH];
	addon_refresh_t *job;
	unsigned int operation_id;
	addon_catalog_state_t state;

	AddonCatalog_Poll ();
	if (!addon_mutex)
		return;
	SDL_LockMutex (addon_mutex);
	state = (addon_catalog_state_t)AddonAtomicGet (&addon_state);
	if (addon_refresh_thread || addon_install_thread ||
		state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_INSTALLING)
	{
		SDL_UnlockMutex (addon_mutex);
		return;
	}
	/* An invalid KEX URL only disables that source; Q1Tools still refreshes. */
	if (!AddonCatalog_IsSafeBaseURL (cl_addon_catalog_url.string, base, sizeof(base)))
		base[0] = 0;
	job = (addon_refresh_t *)malloc (sizeof (*job));
	if (!job)
	{
		q_strlcpy (addon_message, "Could not allocate catalogue worker", sizeof(addon_message));
		AddonAtomicSet (&addon_state, ADDON_CATALOG_ERROR);
		SDL_UnlockMutex (addon_mutex);
		return;
	}
	operation_id = AddonCatalog_NextOperationId ();
	job->operation_id = operation_id;
	q_strlcpy (job->base_url, base, sizeof(job->base_url));
	AddonAtomicSet (&addon_cancelled_operation, 0);
	AddonAtomicSet (&addon_state, ADDON_CATALOG_REFRESHING);
	q_strlcpy (addon_message, "Refreshing add-on catalogue...", sizeof(addon_message));
	addon_refresh_thread = SDL_CreateThread (AddonCatalog_RefreshThread,
		"Addon catalogue", job);
	if (!addon_refresh_thread)
	{
		free (job);
		AddonAtomicSet (&addon_state, ADDON_CATALOG_ERROR);
		q_strlcpy (addon_message, "Could not start catalogue worker", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return;
	}
	addon_operation_sequence = operation_id;
	q_strlcpy (addon_base_url, base, sizeof(addon_base_url));
	AddonAtomicSet (&addon_operation_id, (int)operation_id);
	SDL_UnlockMutex (addon_mutex);
#else
	if (addon_mutex)
		AddonCatalog_SetMessage("Catalogue downloads disabled in this build");
#endif
}

void AddonCatalog_Cancel (void)
{
	AddonCatalog_CancelOperation (AddonCatalog_OperationId ());
}

unsigned int AddonCatalog_OperationId (void)
{
	return addon_mutex ? (unsigned int)AddonAtomicGet (&addon_operation_id) : 0;
}

void AddonCatalog_CancelOperation (unsigned int id)
{
	addon_catalog_state_t state;

	if (!addon_mutex || !id || id > INT_MAX)
		return;
	SDL_LockMutex (addon_mutex);
	state = (addon_catalog_state_t)AddonAtomicGet (&addon_state);
	if (AddonAtomicGet (&addon_operation_id) == (int)id &&
		(state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_INSTALLING) &&
		addon_install_committing_operation != id)
		AddonAtomicSet (&addon_cancelled_operation, (int)id);
	SDL_UnlockMutex (addon_mutex);
}

addon_catalog_state_t AddonCatalog_State (void)
{
	return (addon_catalog_state_t)AddonAtomicGet(&addon_state);
}

const char *AddonCatalog_Message (void)
{
	if (!addon_mutex)
		return "Catalogue unavailable";
	SDL_LockMutex (addon_mutex);
	q_strlcpy (addon_message_snapshot, addon_message, sizeof(addon_message_snapshot));
	SDL_UnlockMutex (addon_mutex);
	return addon_message_snapshot;
}

int AddonCatalog_Count (void)
{
	int count;
	if (!addon_mutex)
		return 0;
	SDL_LockMutex (addon_mutex);
	count = addon_count;
	SDL_UnlockMutex (addon_mutex);
	return count;
}

static const char *AddonCatalog_FindLocalGameDir (const char *gamedir)
{
	const char *case_match = NULL;
	int matches = 0;

	for (const filelist_item_t *item = modlist; item; item = item->next)
	{
		if (!strcmp (item->name, gamedir))
			return item->name;
		if (!q_strcasecmp (item->name, gamedir))
		{
			case_match = item->name;
			++matches;
		}
	}
	return matches == 1 ? case_match : NULL;
}

const char *AddonCatalog_InstalledGameDir (const addon_catalog_entry_t *entry)
{
	const char *local = AddonCatalog_FindLocalGameDir (entry->gamedir);
	if (local || entry->source != ADDON_CATALOG_SOURCE_Q1TOOLS)
		return local;
	for (const filelist_item_t *item = modlist; item; item = item->next)
		if (!q_strcasecmp (COM_ModCanonicalName (item->name), entry->gamedir))
			return item->name;
	return NULL;
}

const addon_catalog_entry_t *AddonCatalog_Entry (int index)
{
	if (!addon_mutex)
		return NULL;
	SDL_LockMutex (addon_mutex);
	if (index < 0 || index >= addon_count)
	{
		SDL_UnlockMutex (addon_mutex);
		return NULL;
	}
	addon_entry_snapshot = addon_entries[index];
	SDL_UnlockMutex (addon_mutex);
	return &addon_entry_snapshot;
}

int AddonCatalog_FindGameDir (const char *gamedir,
	addon_catalog_entry_t *entry)
{
	int i, found = -1;

	if (!addon_mutex || !gamedir || !*gamedir)
		return -1;
	SDL_LockMutex (addon_mutex);
	for (i = 0; i < addon_count; i++)
	{
		if (q_strcasecmp(addon_entries[i].gamedir, gamedir))
			continue;
		if (entry)
			*entry = addon_entries[i];
		found = i;
		break;
	}
	SDL_UnlockMutex (addon_mutex);
	return found;
}

static qboolean AddonCatalog_StartInstallInternal (int index,
	const addon_catalog_entry_t *expected, qboolean allow_unverified)
{
#ifdef USE_CURL
	addon_install_t *job;
	addon_catalog_entry_t *entry;
	unsigned int operation_id;
	addon_catalog_state_t state;

	AddonCatalog_Poll ();
	if (!addon_mutex)
		return false;
	SDL_LockMutex (addon_mutex);
	state = (addon_catalog_state_t)AddonAtomicGet (&addon_state);
	if (addon_install_thread || addon_refresh_thread || state != ADDON_CATALOG_READY)
	{
		q_strlcpy (addon_message, "Catalogue is not ready; refresh before installing",
			sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	if (index < 0 || index >= addon_count)
	{
		q_strlcpy (addon_message, "Catalogue entry is no longer available",
			sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	entry = &addon_entries[index];
	if (expected && !AddonCatalog_EntryMatchesApproved (entry, expected))
	{
		q_strlcpy (addon_message, "Catalogue entry changed; select it again",
			sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	if (AddonCatalog_FindLocalGameDir (entry->gamedir))
	{
		q_strlcpy (addon_message, "Add-on is already installed", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	if (!entry->verified && !allow_unverified)
	{
		q_strlcpy (addon_message, "Unverified: select again to confirm", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	job = (addon_install_t *)malloc (sizeof(*job));
	if (!job)
	{
		q_strlcpy (addon_message, "Could not allocate add-on installer", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	job->entry = *entry;
	q_strlcpy (job->base_url, addon_base_url, sizeof(job->base_url));
	if (q_strlcpy (job->install_root, AddonCatalog_InstallRoot(),
		sizeof(job->install_root)) >= sizeof(job->install_root))
	{
		free (job);
		q_strlcpy (addon_message, "Add-on install root is too long", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	operation_id = AddonCatalog_NextOperationId ();
	job->operation_id = operation_id;
	addon_install_committing_operation = 0;
	AddonAtomicSet (&addon_cancelled_operation, 0);
	AddonAtomicSet (&addon_progress, 0);
	AddonAtomicSet (&addon_state, ADDON_CATALOG_INSTALLING);
	q_strlcpy (addon_message, "Downloading add-on...", sizeof(addon_message));
	addon_install_thread = SDL_CreateThread (AddonCatalog_InstallThread,
		"Addon install", job);
	if (!addon_install_thread)
	{
		free (job);
		AddonAtomicSet (&addon_state, ADDON_CATALOG_ERROR);
		q_strlcpy (addon_message, "Could not start add-on installer", sizeof(addon_message));
		SDL_UnlockMutex (addon_mutex);
		return false;
	}
	addon_operation_sequence = operation_id;
	AddonAtomicSet (&addon_operation_id, (int)operation_id);
	SDL_UnlockMutex (addon_mutex);
	return true;
#else
	(void)index; (void)expected; (void)allow_unverified;
	if (addon_mutex)
		AddonCatalog_SetMessage("Catalogue downloads disabled in this build");
	return false;
#endif
}

qboolean AddonCatalog_StartInstall (int index, qboolean allow_unverified)
{
	return AddonCatalog_StartInstallInternal (index, NULL, allow_unverified);
}

qboolean AddonCatalog_StartInstallApproved (int index,
	const addon_catalog_entry_t *expected, qboolean allow_unverified)
{
	if (!expected)
	{
		if (addon_mutex)
			AddonCatalog_SetMessage ("Catalogue approval entry is missing");
		return false;
	}
	return AddonCatalog_StartInstallInternal (index, expected, allow_unverified);
}

float AddonCatalog_Progress (void)
{
	return (float)AddonAtomicGet(&addon_progress);
}

const char *AddonCatalog_SourceName (addon_catalog_source_t source)
{
	return source == ADDON_CATALOG_SOURCE_Q1TOOLS ? "Q1Tools" : "KEX";
}
