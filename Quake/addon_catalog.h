/*
 * Explicit, asynchronous add-on catalogue. Main-thread callers own user
 * consent and connection flow; this module never changes gamedirs or starts
 * game-network connections itself.
 */
#ifndef _ADDON_CATALOG_H_
#define _ADDON_CATALOG_H_

#define ADDON_CATALOG_MAX_ENTRIES 256
/* Q1Tools splits very large archives; the published list uses at most two. */
#define ADDON_CATALOG_MAX_PARTS 4
#define ADDON_CATALOG_URL_SIZE 256
#define ADDON_CATALOG_SHA256_SIZE 65

typedef enum addon_catalog_source_e
{
	ADDON_CATALOG_SOURCE_KEX,
	ADDON_CATALOG_SOURCE_Q1TOOLS
} addon_catalog_source_t;

typedef struct addon_catalog_part_s
{
	char	url[ADDON_CATALOG_URL_SIZE];
	/* Lower-case hex, or empty when the catalogue supplies no digest. */
	char	sha256[ADDON_CATALOG_SHA256_SIZE];
} addon_catalog_part_t;

typedef enum addon_catalog_state_e
{
	ADDON_CATALOG_IDLE,
	ADDON_CATALOG_REFRESHING,
	ADDON_CATALOG_READY,
	ADDON_CATALOG_INSTALLING,
	ADDON_CATALOG_ERROR,
	ADDON_CATALOG_UNAVAILABLE
} addon_catalog_state_t;

typedef struct addon_catalog_entry_s
{
	char	gamedir[32];
	char	name[64];
	char	author[64];
	char	description[160];
	/* KEX: path relative to the catalogue base URL. Empty for Q1Tools. */
	char	download[160];
	/* KEX: exact pak0.pak bytes. Q1Tools: estimate parsed from size_text,
	 * clamped to INT_MAX, used only for progress display. */
	int		size;
	/* KEX entries are transport-authenticated only; Q1Tools entries are
	 * verified when every downloaded byte is covered by a SHA-256 digest. */
	qboolean	verified;
	addon_catalog_source_t	source;
	/* Q1Tools: a zip archive, possibly split into concatenated parts. */
	qboolean	zip;
	int		num_parts;
	addon_catalog_part_t	parts[ADDON_CATALOG_MAX_PARTS];
	/* Digest of the joined archive, when the catalogue supplies one. */
	char	sha256[ADDON_CATALOG_SHA256_SIZE];
	/* Human-readable size from the catalogue, e.g. "306 MB". */
	char	size_text[16];
} addon_catalog_entry_t;

void AddonCatalog_Init (void);
void AddonCatalog_Shutdown (void);
void AddonCatalog_Poll (void);
void AddonCatalog_Refresh (void);
void AddonCatalog_Cancel (void);
unsigned int AddonCatalog_OperationId (void);
void AddonCatalog_CancelOperation (unsigned int id);
addon_catalog_state_t AddonCatalog_State (void);
const char *AddonCatalog_Message (void);
int AddonCatalog_Count (void);
const addon_catalog_entry_t *AddonCatalog_Entry (int index);
/* Main thread only. The returned name is owned by the installed mod list. */
const char *AddonCatalog_InstalledGameDir (const addon_catalog_entry_t *entry);
qboolean AddonCatalog_EntryMatchesApproved (const addon_catalog_entry_t *current,
	const addon_catalog_entry_t *expected);
/* Returns the raw catalogue index and copies the matching entry atomically. */
int AddonCatalog_FindGameDir (const char *gamedir,
	addon_catalog_entry_t *entry);
qboolean AddonCatalog_StartInstall (int index, qboolean allow_unverified);
qboolean AddonCatalog_StartInstallApproved (int index,
	const addon_catalog_entry_t *expected, qboolean allow_unverified);
float AddonCatalog_Progress (void);
const char *AddonCatalog_SourceName (addon_catalog_source_t source);

#endif /* _ADDON_CATALOG_H_ */
