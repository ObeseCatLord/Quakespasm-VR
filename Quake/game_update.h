/*
 * Updating the game itself from its public GitHub releases, on request.
 */
#ifndef GAME_UPDATE_H
#define GAME_UPDATE_H

typedef enum game_update_state_e
{
	GAME_UPDATE_IDLE, /* not checked yet */
	GAME_UPDATE_CHECKING,
	GAME_UPDATE_CURRENT,
	GAME_UPDATE_AVAILABLE,
	GAME_UPDATE_DOWNLOADING,
	GAME_UPDATE_INSTALLING,
	GAME_UPDATE_READY, /* installed; takes effect after a restart */
	GAME_UPDATE_ERROR
} game_update_state_t;

typedef struct game_update_info_s
{
	game_update_state_t state;
	char				latest[24]; /* empty until known */
	char				message[200];
	uint64_t			bytes_done, bytes_total;
} game_update_info_t;

extern cvar_t cl_updatecheck; /* look for a release when Options opens */

void GameUpdate_Init (void);
void GameUpdate_Shutdown (void);
/* Unless forced, asks GitHub at most once an hour. */
void GameUpdate_Check (qboolean force);
/* Check if needed, then download and install what is newer. */
void GameUpdate_Install (void);
void GameUpdate_Cancel (void);
void GameUpdate_GetInfo (game_update_info_t *info);
void GameUpdate_OpenReleasePage (void);
/* Start the installed version with this session's arguments and quit. A server
 * to join again may be given. */
void GameUpdate_Restart (const char *server);

/* Below, equal or above zero, like strcmp, for versions such as "2.3.15". */
int GameUpdate_CompareVersions (const char *a, const char *b);

#endif
