/*
 * Mod downloads from the game server itself, over the server's own UDP port.
 *
 * A client asks what the server is running before it connects, compares the
 * server's file list with its own copy of the mod and fetches what is missing.
 * All file and hashing work on both sides runs on worker threads: the server's
 * main thread only hands recognised packets over.
 */
#ifndef MOD_TRANSFER_H
#define MOD_TRANSFER_H

struct qsockaddr;

extern cvar_t sv_allowdownload; /* offer the running mod to clients */
extern cvar_t sv_downloadrate;	/* KB/s shared by all downloads, 0 = no limit */
extern cvar_t cl_allowdownload; /* fetch missing or different mods */

void ModTransfer_Init (void);
void ModTransfer_Shutdown (void);

/* ---- server, main thread ---- */

/* True when the packet belongs to this protocol and was consumed. */
qboolean ModTransfer_ServerPacket (ptrdiff_t socket, const struct qsockaddr *address, const byte *data, unsigned int length);
/* The running game changed or its files may have: called for every map. */
void ModTransfer_ServerStart (void);
void ModTransfer_ServerStop (void);
/* Must be called before listening sockets are closed. */
void ModTransfer_ServerForgetSockets (void);

/* ---- client, main thread ---- */

typedef enum modtransfer_state_e
{
	MODTRANSFER_IDLE,
	MODTRANSFER_CHECKING,	 /* asking the server and comparing files */
	MODTRANSFER_NEEDED,		 /* waits for ModTransfer_Proceed or _Cancel */
	MODTRANSFER_WAITING,	 /* the server is busy or still preparing */
	MODTRANSFER_DOWNLOADING,
	MODTRANSFER_INSTALLING,
	MODTRANSFER_FINISHED	 /* see result */
} modtransfer_state_t;

typedef enum modtransfer_result_e
{
	MODTRANSFER_NONE,
	MODTRANSFER_NO_REPLY,	 /* an older server, or not reachable */
	MODTRANSFER_NOT_OFFERED, /* downloads are off, or it runs the base game */
	MODTRANSFER_MATCH,		 /* the installed mod is the server's */
	MODTRANSFER_INSTALLED,	 /* a missing mod was put in the mods folder */
	MODTRANSFER_SERVER_COPY, /* the server's files are in overlay */
	MODTRANSFER_ERROR
} modtransfer_result_t;

typedef struct modtransfer_info_s
{
	modtransfer_state_t	 state;
	modtransfer_result_t result;
	char				 game[MAX_QPATH];
	char				 server_version[24]; /* empty until the server answers */
	char				 overlay[MAX_OSPATH];
	char				 message[160];
	char				 file[MAX_QPATH * 2];
	qboolean			 installed; /* the player has a different copy */
	uint64_t			 bytes_done, bytes_total;
	int					 files_done, files_total;
	double				 bytes_per_second;
} modtransfer_info_t;

/* With cl_allowdownload 0 this only learns the server's game and version.
 * expected_game may be empty. With a name, waits until the server runs it or
 * the timeout (seconds) passes. */
qboolean ModTransfer_Start (const char *server, const char *expected_game, double timeout);
void	 ModTransfer_Proceed (void);
void	 ModTransfer_Cancel (void);
void	 ModTransfer_GetInfo (modtransfer_info_t *info);

#endif
