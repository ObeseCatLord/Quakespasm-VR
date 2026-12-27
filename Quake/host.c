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
// host.c -- coordinates spawning and killing of local servers

#include "quakedef.h"
#include "addon_catalog.h"
#include "mod_transfer.h"
#include "game_update.h"
#include "bgmusic.h"
#include "steam.h"
#include "tasks.h"
#include "vr_input.h"
#include "vr_weapon_calibration.h"
#include "vr_weapon_menu.h"
#include <setjmp.h>
#ifdef _DEBUG
#include "gl_heap.h"
#endif

/*

A server can allways be started, even if the system started out as a client
to a remote system.

A client can NOT be started if the system started as a dedicated server.

Memory is cleared / released when a server or client begins, not when they end.

*/

quakeparms_t *host_parms;

qboolean host_initialized; // true if into command execution

double host_frametime;
double host_rawframetime; // unscaled and unbounded
double realtime;		  // without any filtering or bounding
double oldrealtime;		  // last frame run

int host_framecount;

int minimum_memory;

client_t *host_client; // current client

jmp_buf host_abortserver;

byte  *host_colormap;
float  host_netinterval = 1.0 / HOST_NETITERVAL_FREQ;
cvar_t host_framerate = {"host_framerate", "0", CVAR_NONE}; // set for slow motion
cvar_t host_speeds = {"host_speeds", "0", CVAR_NONE};		// set for running times
cvar_t sv_speeds = {"sv_speeds", "0", CVAR_NONE};			// print per-tick server cost, split by section
cvar_t host_maxfps = {"host_maxfps", "200", CVAR_ARCHIVE};	// johnfitz

cvar_t host_phys_max_ticrate = {"host_phys_max_ticrate", "0", CVAR_NONE}; // vso = [0 = disabled; MAX_PHYSICS_FREQ]

cvar_t host_timescale = {"host_timescale", "0", CVAR_NONE}; // johnfitz
cvar_t max_edicts = {"max_edicts", "32000", CVAR_NONE};		// vso -- changed from 8192 to 32000 = MAX_EDICTS, because there is no performance impact to do so
cvar_t cl_nocsqc = {"cl_nocsqc", "0", CVAR_NONE};			// spike -- blocks the loading of any csqc modules

cvar_t sys_ticrate = {"sys_ticrate", "0.025", CVAR_NONE}; // dedicated server
cvar_t serverprofile = {"serverprofile", "0", CVAR_NONE};

cvar_t fraglimit = {"fraglimit", "0", CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t timelimit = {"timelimit", "0", CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t teamplay = {"teamplay", "0", CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t samelevel = {"samelevel", "0", CVAR_NONE};
cvar_t noexit = {"noexit", "0", CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t skill = {"skill", "1", CVAR_NONE};			// 0 - 3
cvar_t deathmatch = {"deathmatch", "0", CVAR_NONE}; // 0, 1, or 2
cvar_t coop = {"coop", "0", CVAR_NONE};				// 0 or 1
cvar_t sv_save_multiplayer = {"sv_save_multiplayer", "1", CVAR_NONE};
cvar_t sv_coop_autosave = {"sv_coop_autosave", "-1", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_autosave_slots = {"sv_coop_autosave_slots", "4", CVAR_NONE};
cvar_t sv_coop_autosave_min_interval = {"sv_coop_autosave_min_interval", "30", CVAR_NONE};
cvar_t sv_coop_autosave_kill_interval = {"sv_coop_autosave_kill_interval", "10", CVAR_NONE};
cvar_t sv_coop_classic = {"sv_coop_classic", "0", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_noplayerclip = {"sv_coop_noplayerclip", "-1", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_notelefrag = {"sv_coop_notelefrag", "-1", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_weapon_targetfix = {"sv_coop_weapon_targetfix", "-1", CVAR_ARCHIVE};
cvar_t sv_coop_pickup_targetlog = {"sv_coop_pickup_targetlog", "0", CVAR_NONE};
cvar_t sv_coop_pickup_targetfix = {"sv_coop_pickup_targetfix", "0", CVAR_NONE};
cvar_t sv_coop_pickup_targetfix_classes = {"sv_coop_pickup_targetfix_classes", "", CVAR_NONE};
cvar_t sv_coop_supply_respawn = {"sv_coop_supply_respawn", "1", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_supply_respawn_time = {"sv_coop_supply_respawn_time", "30", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_progression_item_respawn = {"sv_coop_progression_item_respawn", "-1", CVAR_ARCHIVE | CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_progression_item_respawn_time = {"sv_coop_progression_item_respawn_time", "5", CVAR_NOTIFY | CVAR_SERVERINFO};
cvar_t sv_coop_progression_item_respawn_classes = {"sv_coop_progression_item_respawn_classes", "item_jboots item_jboots_timed item_artifact_envirosuit item_artifact_wetsuit item_artifact_airtank item_artifact_divingsuit", CVAR_NOTIFY | CVAR_SERVERINFO};

/* Co-op compatibility switches use a tri-state value: -1 inherits the
 * profile, while 0 and 1 are explicit per-feature overrides. */
qboolean SV_CoopFeatureEnabled (const cvar_t *feature, qboolean modern_default)
{
	if (feature && isfinite (feature->value) && feature->value >= 0.0f)
		return feature->value >= 1.0f;
	return sv_coop_classic.value ? false : modern_default;
}

cvar_t pausable = {"pausable", "1", CVAR_NONE};

cvar_t autoload = {"autoload", "1", CVAR_ARCHIVE_GAME};
cvar_t autofastload = {"autofastload", "0", CVAR_ARCHIVE_GAME};
cvar_t sv_autosave = {"sv_autosave", "1", CVAR_ARCHIVE};
cvar_t sv_autosave_interval = {"sv_autosave_interval", "30", CVAR_ARCHIVE};

cvar_t developer = {"developer", "0", CVAR_NONE};
cvar_t map_checks = {"map_checks", "0", CVAR_NONE};

static cvar_t pr_engine = {"pr_engine", ENGINE_NAME_AND_VER, CVAR_NONE};
cvar_t		  temp1 = {"temp1", "0", CVAR_NONE};

cvar_t devstats = {"devstats", "0", CVAR_NONE}; // johnfitz -- track developer statistics that vary every frame

cvar_t campaign = {"campaign", "0", CVAR_NONE};	  // for the 2021 rerelease
cvar_t horde = {"horde", "0", CVAR_NONE};		  // for the 2021 rerelease
cvar_t sv_cheats = {"sv_cheats", "0", CVAR_NONE}; // for the 2021 rerelease

devstats_t		dev_stats, dev_peakstats;
overflowtimes_t dev_overflows; // this stores the last time overflow messages were displayed, not the last time overflows occured

/*
================
Max_Edicts_f -- johnfitz
================
*/
static void Max_Edicts_f (cvar_t *var)
{
	// TODO: clamp it here?
	if (cls.state == ca_connected || sv.active)
		Con_Printf ("Changes to max_edicts will not take effect until the next time a map is loaded.\n");
}

// forward declarations for below...
static void Max_Fps_f (cvar_t *var);
static void Phys_Ticrate_f (cvar_t *var);

/*
================
Max_Fps_f -- ericw
================
*/
static void Max_Fps_f (cvar_t *var)
{
	// host_phys_max_ticrate overrides normal behaviour
	if (host_phys_max_ticrate.value > 0)
	{
		Phys_Ticrate_f (&host_phys_max_ticrate);
		return;
	}

	if (var->value > MAX_PHYSICS_FREQ || var->value <= 0)
	{
		if (!host_netinterval)
			Con_Printf ("Using renderer/network isolation.\n");
		host_netinterval = 1.0 / HOST_NETITERVAL_FREQ;
	}
	else
	{
		if (host_netinterval)
			Con_Printf ("Disabling renderer/network isolation.\n");
		host_netinterval = 0;

		if (var->value > MAX_PHYSICS_FREQ)
			Con_Warning ("host_maxfps above 72 breaks physics.\n");
	}
}

/*
================
Phys_Ticrate_f -- vso
================
*/
static void Phys_Ticrate_f (cvar_t *var)
{
	if (var->value > 0)
	{
		// clamp within valid limits, authorize float values
		var->value = CLAMP (0.0, var->value, MAX_PHYSICS_FREQ);

		Con_Printf ("Using max physics tics rate = %dHz.\n", (int)var->value);
		host_netinterval = 1.0 / var->value;
	}
	else
	{
		Con_Printf ("Disable max physics tics rate, using host_maxfps control...\n");
		// apply max_fps policy
		Max_Fps_f (&host_maxfps);
	}
}

/*
================
Host_EndGame
================
*/
void Host_EndGame (const char *message, ...)
{
	va_list argptr;
	char	string[1024];

	va_start (argptr, message);
	q_vsnprintf (string, sizeof (string), message, argptr);
	va_end (argptr);
	Con_DPrintf ("Host_EndGame: %s\n", string);
	SV_CoopFriendlyFireReset ();
	SV_ClearVRWeaponPoseScope ();
	SV_CoopRespawnCancelBorrowedPolicy (NULL, NULL);

	PR_SwitchQCVM (NULL);

	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_EndGame: %s\n", string); // dedicated servers exit

	if (cls.demonum != -1 && !cls.timedemo)
		CL_NextDemo ();
	else
		CL_Disconnect ();

	longjmp (host_abortserver, 1);
}

/*
================
Host_Error

This shuts down both the client and server
================
*/
void Host_Error (const char *error, ...)
{
	va_list			argptr;
	char			string[1024];
	static THREAD_LOCAL qboolean inerror = false;
	qboolean recover_client_qc;

	if (inerror)
		Sys_Error ("Host_Error: recursively entered");

	va_start (argptr, error);
	q_vsnprintf (string, sizeof (string), error, argptr);
	va_end (argptr);
	/* Only this GUI task's armed CSQC draw owns a live screen jump target.
	 * An unrelated worker cannot jump to the main thread's host frame. */
	recover_client_qc = SCR_CSQCErrorRecoveryArmed () && qcvm == &cl.qcvm;
	if (Tasks_IsWorker () && !recover_client_qc)
		Sys_Error ("Host_Error outside CSQC draw on worker: %s", string);
	inerror = true;
	PR_BonkSkinAbort (qcvm);
	if (!recover_client_qc && qcvm != &sv.qcvm)
		PR_BonkSkinAbort (&sv.qcvm);
	SV_CoopFriendlyFireReset ();
	SV_ClearVRWeaponPoseScope ();
	SV_CoopRespawnCancelBorrowedPolicy (NULL, NULL);

	Sys_DebugBreak ();

	if (!Sys_IsInDebugger ())
	{
		const char *captured_stack_trace = Sys_StackTrace ();

		Con_Printf ("================ STACK TRACE ================\n");

		// captured_stack_trace is long, split it into lines and Con_Printf each one
		size_t nb_lines = 0;
		char **stack_lines = q_strsplit ((char *)captured_stack_trace, "\r\n", &nb_lines);

		for (size_t line_index = 0; line_index < nb_lines; line_index++)
		{
			Con_Printf ("%s\n", stack_lines[line_index]);
		}

		Mem_Free (captured_stack_trace);
		Mem_Free (stack_lines);

		Con_Printf ("=============================================\n");
	}

	PR_SwitchQCVM (NULL);

	SCR_EndLoadingPlaque (); // reenable screen updates

	Con_Printf ("Host_Error: %s\n", string);

	if (recover_client_qc)
	{
		inerror = false;
		SCR_JumpToCSQCErrorRecovery ();
	}

	Con_Redirect (NULL);

	if (sv.active)
		Host_ShutdownServer (false);

	if (cls.state == ca_dedicated)
		Sys_Error ("Host_Error: %s\n", string); // dedicated servers exit

	CL_Disconnect ();
	cls.demonum = -1;
	cl.intermission = 0; // johnfitz -- for errors during intermissions (changelevel with no map found, etc.)

	inerror = false;

	longjmp (host_abortserver, 1);
}

/*
================
Host_FindMaxClients
================
*/
void Host_FindMaxClients (void)
{
	int i;

	svs.maxclients = 1;

	i = COM_CheckParm ("-dedicated");
	if (i)
	{
		cls.state = ca_dedicated;
		if (i != (com_argc - 1))
		{
			svs.maxclients = atoi (com_argv[i + 1]);
		}
		else
			svs.maxclients = 8;
	}
	else
		cls.state = ca_disconnected;

	i = COM_CheckParm ("-listen");
	if (i)
	{
		if (cls.state == ca_dedicated)
			Sys_Error ("Only one of -dedicated or -listen can be specified");
		if (i != (com_argc - 1))
			svs.maxclients = atoi (com_argv[i + 1]);
		else
			svs.maxclients = 8;
	}
	if (svs.maxclients < 1)
		svs.maxclients = 8;
	else if (svs.maxclients > MAX_SCOREBOARD)
		svs.maxclients = MAX_SCOREBOARD;

	svs.maxclientslimit = MAX_SCOREBOARD;
	svs.clients = (struct client_s *)Mem_Alloc (svs.maxclientslimit * sizeof (client_t));

	if (svs.maxclients > 1)
		Cvar_SetQuick (&deathmatch, "1");
	else
		Cvar_SetQuick (&deathmatch, "0");
}

void Host_Version_f (void)
{
	Con_Printf ("Quake Version %1.2f\n", VERSION);
	Con_Printf ("QuakeSpasm Version " QUAKESPASM_VER_STRING "\n");
	Con_Printf ("vkQuake Version " ENGINE_NAME_AND_VER "\n");

#if defined(DEBUG) || defined(_DEBUG)
	const char *build_str_suffix = "(DEBUG build)";
#else
	const char *build_str_suffix = "";
#endif
	Con_Printf ("Exe: %s %s %s\n", __TIME__, __DATE__, build_str_suffix);
}

/* cvar callback functions : */
void Host_Callback_Notify (cvar_t *var)
{
	if (sv.active)
		SV_BroadcastPrintf ("\"%s\" changed to \"%s\"\n", var->name, var->string);
}

static void Host_WriteConfig_f (void);

/*
=======================
Host_InitLocal
======================
*/
void Host_InitLocal (void)
{
	Cmd_AddCommand ("version", Host_Version_f);
	Cmd_AddCommand ("writeconfig", Host_WriteConfig_f);

	Host_InitCommands ();

	Cvar_RegisterVariable (&pr_engine);
	Cvar_RegisterVariable (&host_framerate);
	Cvar_RegisterVariable (&host_speeds);
	Cvar_RegisterVariable (&sv_speeds);
	Cvar_RegisterVariable (&host_maxfps); // johnfitz
	Cvar_SetCallback (&host_maxfps, Max_Fps_f);
	Cvar_RegisterVariable (&host_phys_max_ticrate); // vso
	Cvar_SetCallback (&host_phys_max_ticrate, Phys_Ticrate_f);
	Cvar_RegisterVariable (&host_timescale); // johnfitz

	Cvar_RegisterVariable (&cl_nocsqc);	 // spike
	Cvar_RegisterVariable (&max_edicts); // johnfitz
	Cvar_SetCallback (&max_edicts, Max_Edicts_f);
	Cvar_RegisterVariable (&devstats); // johnfitz

	Cvar_RegisterVariable (&sys_ticrate);
	Cvar_RegisterVariable (&serverprofile);

	Cvar_RegisterVariable (&fraglimit);
	Cvar_RegisterVariable (&timelimit);
	Cvar_RegisterVariable (&teamplay);
	Cvar_SetCallback (&fraglimit, Host_Callback_Notify);
	Cvar_SetCallback (&timelimit, Host_Callback_Notify);
	Cvar_SetCallback (&teamplay, Host_Callback_Notify);
	Cvar_RegisterVariable (&samelevel);
	Cvar_RegisterVariable (&noexit);
	Cvar_SetCallback (&noexit, Host_Callback_Notify);
	Cvar_RegisterVariable (&skill);
	Cvar_RegisterVariable (&developer);
	Cvar_RegisterVariable (&map_checks);
	Cvar_RegisterVariable (&coop);
	Cvar_RegisterVariable (&sv_nofriendlyfire);
	Cvar_SetCallback (&sv_nofriendlyfire, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_save_multiplayer);
	Cvar_RegisterVariable (&sv_coop_autosave);
	Cvar_SetCallback (&sv_coop_autosave, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_autosave_slots);
	Cvar_RegisterVariable (&sv_coop_autosave_min_interval);
	Cvar_RegisterVariable (&sv_coop_autosave_kill_interval);
	Cvar_RegisterVariable (&sv_coop_classic);
	Cvar_SetCallback (&sv_coop_classic, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_noplayerclip);
	Cvar_SetCallback (&sv_coop_noplayerclip, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_notelefrag);
	Cvar_SetCallback (&sv_coop_notelefrag, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_weapon_targetfix);
	Cvar_RegisterVariable (&sv_coop_pickup_targetlog);
	Cvar_RegisterVariable (&sv_coop_pickup_targetfix);
	Cvar_RegisterVariable (&sv_coop_pickup_targetfix_classes);
	Cvar_RegisterVariable (&sv_coop_supply_respawn);
	Cvar_SetCallback (&sv_coop_supply_respawn, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_supply_respawn_time);
	Cvar_SetCallback (&sv_coop_supply_respawn_time, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_progression_item_respawn);
	Cvar_SetCallback (&sv_coop_progression_item_respawn, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_progression_item_respawn_time);
	Cvar_SetCallback (&sv_coop_progression_item_respawn_time, Host_Callback_Notify);
	Cvar_RegisterVariable (&sv_coop_progression_item_respawn_classes);
	Cvar_SetCallback (&sv_coop_progression_item_respawn_classes, Host_Callback_Notify);
	Cvar_RegisterVariable (&deathmatch);

	Cvar_RegisterVariable (&campaign);
	Cvar_RegisterVariable (&horde);
	Cvar_RegisterVariable (&sv_cheats);

	Cvar_RegisterVariable (&pausable);

	Cvar_RegisterVariable (&autoload);
	Cvar_RegisterVariable (&autofastload);
	Cvar_RegisterVariable (&sv_autosave);
	Cvar_RegisterVariable (&sv_autosave_interval);

	Cvar_RegisterVariable (&temp1);

	Host_FindMaxClients ();
}

/*
===============
Host_WriteConfiguration

Writes archived cvars to the global config and game-local state to the
current game config.
===============
*/
static void Host_WritePostConfiguration (void)
{
	const char *path = Cmd_PostConfigWritePath ();
	char temp_path[MAX_OSPATH];
	FILE *f;
	qboolean failed;
	FILE *profile, *native;

	if (!path)
		return;
	// Native vkQuake.cfg saves keep their split global/game ownership.
	profile = Sys_fopen (path, "rb");
	if (!profile)
		return;
	for (int game = 0; game < 2; ++game)
	{
		q_snprintf (temp_path, sizeof (temp_path), "%s/" CONFIG_NAME,
			game ? com_gamedir : COM_GetWriteRoot ());
		native = Sys_fopen (temp_path, "rb");
		failed = native && Sys_SameFile (profile, native);
		if (native)
			fclose (native);
		if (failed)
		{
			fclose (profile);
			Con_Warning ("Postcfg write-back conflicts with native " CONFIG_NAME "; keeping native save policy\n");
			return;
		}
	}
	fclose (profile);
	// Exclusive creation leaves an existing file/symlink/hardlink untouched. One
	// left by an interrupted save must not block later ones: try other names.
	f = NULL;
	for (int attempt = 0; !f && attempt < 16; ++attempt)
	{
		if ((size_t)(attempt ? q_snprintf (temp_path, sizeof (temp_path), "%s.%d.tmp", path, attempt) :
							   q_snprintf (temp_path, sizeof (temp_path), "%s.tmp", path)) >= sizeof (temp_path))
		{
			Con_Warning ("Postcfg write path is too long\n");
			return;
		}
		f = Sys_fopen (temp_path, "wx");
	}
	if (!f)
	{
		Con_Warning ("Couldn't write postcfg %s\n", path);
		return;
	}
	// Reuse the existing global profile format, retaining native config saves.
	Key_WriteBindings (f);
	Cvar_WriteVariables (f, CVAR_ARCHIVE | CVAR_ARCHIVE_GAME);
	fprintf (f, "vid_restart\n+mlook\n");
	failed = ferror (f) != 0;
	if (fclose (f) != 0)
		failed = true;
	if (failed || Sys_rename (temp_path, path) != 0)
	{
		Sys_remove (temp_path);
		Con_Warning ("Couldn't replace postcfg %s; previous profile retained\n", path);
	}
}

void Host_WriteConfiguration (void)
{
	FILE *f;

	// dedicated servers initialize the host but don't parse and set the config cvars
	if (host_initialized && !isDedicated && !host_parms->errstate)
	{
		Host_WritePostConfiguration ();
		f = COM_FOpenConfigFile (true, "w");
		if (!f)
		{
			Con_Printf ("Couldn't write global " CONFIG_NAME ".\n");
			return;
		}

		// VID_SyncCvars (); //johnfitz -- write actual current mode to config file, in case cvars were messed with

		Cvar_WriteVariables (f, CVAR_ARCHIVE);
		fprintf (f, "vid_restart\n");
		fclose (f);

		f = COM_FOpenConfigFile (false, "w");
		if (!f)
		{
			Con_Printf ("Couldn't write game " CONFIG_NAME ".\n");
			return;
		}

		Key_WriteBindings (f);
		Cvar_WriteVariables (f, CVAR_ARCHIVE_GAME);
		fprintf (f, "+mlook\n"); // always enable mouse look on config, can be overriden by -mlook in autoexec.cfg
		fclose (f);
	}
}

/*
=======================
Host_WriteConfig_f

Writes the global and game configs, or everything into a single named file in the game directory
=======================
*/
static void Host_WriteConfig_f (void)
{
	char  name[MAX_QPATH];
	char  fullname[MAX_OSPATH];
	FILE *f;

	if (Cmd_Argc () < 2)
	{
		Host_WriteConfiguration ();
		return;
	}

	q_strlcpy (name, Cmd_Argv (1), sizeof (name));
	if (strstr (name, "..") || strchr (name, ':') || name[0] == '/' || name[0] == '\\')
	{
		Con_Printf ("Invalid config name \"%s\".\n", name);
		return;
	}
	COM_AddExtension (name, ".cfg", sizeof (name));

	if (!host_initialized || isDedicated || host_parms->errstate)
		return;

	q_snprintf (fullname, sizeof (fullname), "%s/%s", com_gamedir, name);
	f = Sys_fopen (fullname, "w");
	if (!f)
	{
		Con_Printf ("Couldn't write %s.\n", name);
		return;
	}

	Key_WriteBindings (f);
	Cvar_WriteVariables (f, CVAR_ARCHIVE | CVAR_ARCHIVE_GAME);
	fprintf (f, "vid_restart\n");
	fprintf (f, "+mlook\n");
	fclose (f);

	Con_SafePrintf ("Wrote ");
	Con_LinkPrintf (fullname, "%s", name);
	Con_SafePrintf (".\n");
}

/*
=================
SV_ClientPrintf

Sends text across to be displayed
FIXME: make this just a stuffed echo?
=================
*/
void SV_ClientPrintf (const char *fmt, ...)
{
	va_list argptr;
	char	string[1024];

	va_start (argptr, fmt);
	q_vsnprintf (string, sizeof (string), fmt, argptr);
	va_end (argptr);

	MSG_WriteByte (&host_client->message, svc_print);
	MSG_WriteString (&host_client->message, string);
}

/*
=================
SV_BroadcastPrintf

Sends text to all active clients
=================
*/
void SV_BroadcastPrintf (const char *fmt, ...)
{
	va_list argptr;
	char	string[1024];
	int		i;

	va_start (argptr, fmt);
	q_vsnprintf (string, sizeof (string), fmt, argptr);
	va_end (argptr);

	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active && svs.clients[i].spawned)
		{
			MSG_WriteByte (&svs.clients[i].message, svc_print);
			MSG_WriteString (&svs.clients[i].message, string);
		}
	}
}

/*
=================
Host_ClientCommands

Send text over to the client to be executed
=================
*/
void Host_ClientCommands (const char *fmt, ...)
{
	va_list argptr;
	char	string[1024];

	va_start (argptr, fmt);
	q_vsnprintf (string, sizeof (string), fmt, argptr);
	va_end (argptr);

	MSG_WriteByte (&host_client->message, svc_stufftext);
	MSG_WriteString (&host_client->message, string);
}

/*
=====================
SV_DropClient

Called when the player is getting totally kicked off the host
if (crash = true), don't bother sending signofs
=====================
*/
void SV_DropClient (qboolean crash)
{
	int		  saveSelf;
	int		  i;
	client_t *client;
	qboolean resume_friendly_fire;
	const unsigned int retired_generation = host_client->vrik_generation;
	const int retired_slot = (int)(host_client - svs.clients);
	resume_friendly_fire = SV_CoopFriendlyFireSuspend ();
	SV_CoopRespawnCancelBorrowedPolicy (host_client, host_client->edict);

	if (!crash)
	{
		// send any final messages (don't check for errors)
		if (NET_CanSendMessage (host_client->netconnection))
		{
			MSG_WriteByte (&host_client->message, svc_disconnect);
			NET_SendMessage (host_client->netconnection, &host_client->message);
		}

		if (host_client->edict && host_client->spawned)
		{
			// call the prog function for removing a client
			// this will set the body to a dead frame, among other things
			qcvm_t *oldvm = qcvm;
			PR_SwitchQCVM (NULL);
			PR_SwitchQCVM (&sv.qcvm);
			saveSelf = pr_global_struct->self;
			pr_global_struct->self = EDICT_TO_PROG (host_client->edict);
			PR_ExecuteProgram (pr_global_struct->ClientDisconnect);
			SV_CoopSharedReconcileClientDeath (host_client->edict);
			pr_global_struct->self = saveSelf;
			PR_SwitchQCVM (NULL);
			PR_SwitchQCVM (oldvm);
		}

		Sys_Printf ("Client %s removed\n", host_client->name);
	}

	// break the net connection
	NET_Close (host_client->netconnection);
	host_client->netconnection = NULL;

	SVFTE_DestroyFrames (host_client); // release any delta state

	// free the client (the body stays around)
	host_client->active = false;
	host_client->name[0] = 0;
	host_client->old_frags = -999999;
	host_client->metadata_serverinfo_pending = false;
	host_client->metadata_userinfo_dirty = 0;
	SV_MetadataRetireSlot (retired_slot);
	SV_CoopSharedResetClientSlot (retired_slot);
	SV_CoopRespawnInventoryResetClientSlot (retired_slot);
	net_activeconnections--;

	// send notification to all clients
	for (i = 0, client = svs.clients; i < svs.maxclients; i++, client++)
	{
		if (retired_slot >= 0 && retired_slot < MAX_SCOREBOARD)
		{
			client->vrik_admitted_generation[retired_slot] = 0;
			client->vrik_relay_sequence_valid[retired_slot] = false;
			client->vrik_relay_generation[retired_slot] = 0;
			client->vrik_relay_sequence[retired_slot] = 0;
		}
		if (!client->knowntoqc)
			continue;

		MSG_WriteByte (&client->message, svc_updatename);
		MSG_WriteByte (&client->message, retired_slot);
		MSG_WriteString (&client->message, "");
		MSG_WriteByte (&client->message, svc_updatecolors);
		MSG_WriteByte (&client->message, retired_slot);
		MSG_WriteByte (&client->message, 0);

		MSG_WriteByte (&client->message, svc_updatefrags);
		MSG_WriteByte (&client->message, retired_slot);
		MSG_WriteShort (&client->message, 0);

		/* Append an optional legacy retirement after required scoreboard updates. */
		if (client != host_client && client->vrik_protocol_version &&
			client->vrik_protocol_version < VRIK_ADMISSION_PROTOCOL_VERSION &&
			retired_generation)
			SV_AppendVRIKRetirement (client, retired_slot, retired_generation);
	}

	if (resume_friendly_fire)
		SV_CoopFriendlyFireResume ();
}

/*
==================
Host_ShutdownServer

This only happens at the end of a game, not between levels
==================
*/
void Host_ShutdownServer (qboolean crash)
{
	Host_SavegameDrain ();
	int		  i;
	int		  count;
	sizebuf_t buf;
	byte	  message[4];
	double	  start;

	SV_CoopFriendlyFireReset ();
	if (!sv.active)
		return;

	sv.active = false;
	ModTransfer_ServerStop ();

	// stop all client sounds immediately
	if (cls.state == ca_connected)
		CL_Disconnect ();

	// flush any pending messages - like the score!!!
	start = Sys_DoubleTime ();
	do
	{
		count = 0;
		for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
		{
			if (host_client->active && host_client->message.cursize && host_client->netconnection)
			{
				if (NET_CanSendMessage (host_client->netconnection))
				{
					NET_SendMessage (host_client->netconnection, &host_client->message);
					SZ_Clear (&host_client->message);
				}
				else
				{
					NET_GetMessage (host_client->netconnection);
					count++;
				}
			}
		}
		if ((Sys_DoubleTime () - start) > 3.0)
			break;
	} while (count);

	// make sure all the clients know we're disconnecting
	buf.data = message;
	buf.maxsize = 4;
	buf.cursize = 0;
	MSG_WriteByte (&buf, svc_disconnect);
	count = NET_SendToAll (&buf, 5.0);
	if (count)
		Con_Printf ("Host_ShutdownServer: NET_SendToAll failed for %u clients\n", count);

	PR_SwitchQCVM (&sv.qcvm);
	for (i = 0, host_client = svs.clients; i < svs.maxclients; i++, host_client++)
		if (host_client->active)
			SV_DropClient (crash);

	qcvm->worldmodel = NULL;
	PR_SwitchQCVM (NULL);

	//
	// clear structures
	//
	//	memset (&sv, 0, sizeof(sv)); // ServerSpawn already do this by Host_ClearMemory
	memset (svs.clients, 0, svs.maxclientslimit * sizeof (client_t));
}

/*
================
Host_ClearMemory

This clears all the memory used by both the client and server, but does
not reinitialize anything.
================
*/
qboolean host_clearing_memory; // map teardown frees synchronously, never through garbage rings

void Host_ClearMemory (void)
{
	Host_SavegameDrain ();
	SV_CoopFriendlyFireReset ();
	SV_ClearVRWeaponPoseScope ();
	if (cl.qcvm.extfuncs.CSQC_Shutdown)
	{
		PR_SwitchQCVM (&cl.qcvm);
		PR_ExecuteProgram (qcvm->extfuncs.CSQC_Shutdown);
		qcvm->extfuncs.CSQC_Shutdown = 0;
		PR_SwitchQCVM (NULL);
	}

	Con_DPrintf ("Clearing memory\n");
	host_clearing_memory = true;
	Sky_ClearAll ();
	Mod_ClearAll ();
	host_clearing_memory = false;
	if (!isDedicated)
		S_ClearAll ();
	cls.signon = 0;
	if (sv.loadgame_client_edicts)
		Mem_Free (sv.loadgame_client_edicts);
	PR_ClearProgs (&sv.qcvm);
	Mem_Free (sv.static_entities); // spike -- this is dynamic too, now
	for (int i = 0; i < sv.num_signon_buffers; ++i)
		Mem_Free (sv.signon_buffers[i]);
	for (int i = 1; i < MAX_PARTICLETYPES; ++i)
		Mem_Free (sv.particle_precache[i]);
	memset (&sv, 0, sizeof (sv));

	CL_FreeState ();
}

//==============================================================================
//
// Host Frame
//
//==============================================================================

/*
===================
Host_FilterTime

Returns false if the time is too short to run a frame
===================
*/
qboolean Host_FilterTime (float time)
{
	float maxfps; // johnfitz
	float min_frame_time;
	float delta_since_last_frame;

	realtime += time;
	delta_since_last_frame = realtime - oldrealtime;

	if (host_maxfps.value)
	{
		// johnfitz -- max fps cvar
		maxfps = CLAMP (10.0, host_maxfps.value, 1000.0);

		// Check if we still have more than 2ms till next frame and if so wait for "1ms"
		// E.g. Windows is not a real time OS and the sleeps can vary in length even with timeBeginPeriod(1)
		min_frame_time = 1.0f / maxfps;
		if ((min_frame_time - delta_since_last_frame) > (2.0f / 1000.0f))
			SDL_Delay (1);

		if (!cls.timedemo && (delta_since_last_frame < min_frame_time))
			return false; // framerate is too high
						  // johnfitz
	}

	host_frametime = host_rawframetime = delta_since_last_frame;
	oldrealtime = realtime;
	/* Single player slows while the desktop weapon wheel is open. */
	host_frametime *= VR_WeaponMenu_TimeScale ();

	if (cls.demoplayback && cls.demospeed != 1.f && cls.demospeed > 0.f)
		host_frametime *= cls.demospeed;
	// johnfitz -- host_timescale is more intuitive than host_framerate
	else if (host_timescale.value > 0)
		host_frametime *= host_timescale.value;
	// johnfitz
	else if (host_framerate.value > 0)
		host_frametime = host_framerate.value;
	else if (host_maxfps.value)								  // don't allow really long or short frames
		host_frametime = CLAMP (0.0001, host_frametime, 0.1); // johnfitz -- use CLAMP

	return true;
}

/*
===================
Host_GetConsoleCommands

Add them exactly as if they had been typed at the console
===================
*/
void Host_GetConsoleCommands (void)
{
	const char *cmd;

	/* Graphical clients ignore stdin unless asked (-consoleinput): automated
	 * tests drive a client through its console like a dedicated server. */
	static int console_input = -1;
	if (console_input < 0)
		console_input = COM_CheckParm ("-consoleinput") ? 1 : 0;
	if (!isDedicated && !console_input)
		return;

	while (1)
	{
		cmd = Sys_ConsoleInput ();
		if (!cmd)
			break;
		// Sys_ConsoleInput strips the line ending; without it, two lines read in
		// the same frame would run as one command ("mapname" + "quit").
		Cbuf_AddText (cmd);
		Cbuf_AddText ("\n");
	}
}

/*
==================
Host_ServerFrame
==================
*/
void Host_ServerFrame (void)
{
	int			  i, active; // johnfitz
	edict_t		 *ent;		 // johnfitz
	double		  t0 = 0, t1 = 0, t2 = 0, t3 = 0, t4 = 0;
	static double clients_ms, physics_ms, stats_ms, send_ms, interval_start;
	static int	  ticks;

	SV_CoopFriendlyFireReset ();
	if (sv_speeds.value)
		t0 = Sys_DoubleTime ();

	// run the world state
	pr_global_struct->frametime = host_frametime;

	// set the time and clear the general datagram
	SV_ClearDatagram ();

	// check for new clients
	SV_CheckForNewClients ();

	// read client messages
	SV_RunClients ();

	if (sv_speeds.value)
		t1 = Sys_DoubleTime ();

	// move things around and think
	// always pause in single player if in console or menus
	if (!sv.paused && (svs.maxclients > 1 || key_dest == key_game))
	{
		SV_Physics ();
		SV_FinishPrivateUsercmds ();
		Host_AutosaveFrame ();
	}

	if (sv_speeds.value)
		t2 = Sys_DoubleTime ();

	// johnfitz -- devstats
	// the count is only observable through the devstats overlay and a developer warning, so don't walk every edict per tick unless one of them can see it
	if (cls.signon == SIGNONS && (devstats.value || developer.value))
	{
		for (i = 0, active = 0; i < qcvm->num_edicts; i++)
		{
			ent = EDICT_NUM (i);
			if (!ent->free)
				active++;
		}
		if (active > 600 && dev_peakstats.edicts <= 600)
			Con_DWarning ("%i edicts exceeds standard limit of 600 (max = %d).\n", active, qcvm->max_edicts);
		dev_stats.edicts = active;
		dev_peakstats.edicts = q_max (active, dev_peakstats.edicts);
	}
	// johnfitz

	if (sv_speeds.value)
		t3 = Sys_DoubleTime ();

	// send all messages to the clients
	SV_SendClientMessages ();

	extern double sv_speeds_think_ms, sv_speeds_pusher_ms, sv_speeds_build_ms;
	extern int	  sv_speeds_thinks, sv_speeds_pushers, sv_speeds_pushables, sv_speeds_grid_entries;

	if (!sv_speeds.value && interval_start != 0)
	{
		// reset on toggle so a later enable doesn't average across the gap
		clients_ms = physics_ms = stats_ms = send_ms = 0;
		sv_speeds_think_ms = sv_speeds_pusher_ms = sv_speeds_build_ms = 0;
		sv_speeds_thinks = sv_speeds_pushers = sv_speeds_pushables = sv_speeds_grid_entries = 0;
		ticks = 0;
		interval_start = 0;
	}

	if (sv_speeds.value)
	{
		t4 = Sys_DoubleTime ();
		clients_ms += (t1 - t0) * 1000.0;
		physics_ms += (t2 - t1) * 1000.0;
		stats_ms += (t3 - t2) * 1000.0;
		send_ms += (t4 - t3) * 1000.0;
		ticks++;
		if (interval_start == 0)
			interval_start = t0;
		if (t4 - interval_start >= 1.0)
		{
			double physics = physics_ms / ticks;
			double pushers = sv_speeds_pusher_ms / ticks;
			double thinks = sv_speeds_think_ms / ticks;
			double build = sv_speeds_build_ms / ticks;
			Con_Printf (
				"sv_speeds: %3d ticks | clients %.3f | physics %.3f [pushers %.3f (%.0f) thinks %.3f (%.0f) build %.3f loop %.3f] | stats %.3f | send %.3f "
				"ms/tick | %d edicts, %.0f pushables, %.0f grid entries\n",
				ticks, clients_ms / ticks, physics, pushers, (double)sv_speeds_pushers / ticks, thinks, (double)sv_speeds_thinks / ticks, build,
				physics - pushers - thinks - build, stats_ms / ticks, send_ms / ticks, qcvm->num_edicts, (double)sv_speeds_pushables / ticks,
				(double)sv_speeds_grid_entries / ticks);
			clients_ms = physics_ms = stats_ms = send_ms = 0;
			sv_speeds_think_ms = sv_speeds_pusher_ms = sv_speeds_build_ms = 0;
			sv_speeds_thinks = sv_speeds_pushers = sv_speeds_pushables = sv_speeds_grid_entries = 0;
			ticks = 0;
			interval_start = t4;
		}
	}
	SV_CoopFriendlyFireReset ();
}

// Used by cl.qcvm.GetModel so SSQC and CSQC can share model builtins.
static qmodel_t *CL_ModelForIndex (int index)
{
	if (index < 0 || index >= MAX_MODELS)
		return NULL;
	return cl.model_precache[index];
}

/* Arcane Dimensions' CSQC (also shipped unchanged by AD-based mods such as
 * jams) draws split status bars whose spacing assumes a 960+ unit canvas. */
qboolean cl_csqc_ad_split_hud;
qboolean cl_csqc_hrot_split_hud;

static void CL_LoadCSProgs (void)
{
	PR_ClearProgs (&cl.qcvm);
	cl_csqc_ad_split_hud = false;
	cl_csqc_hrot_split_hud = false;
	if (pr_checkextension.value && !cl_nocsqc.value)
	{ // only try to use csqc if qc extensions are enabled.
		char		 versionedname[MAX_QPATH];
		unsigned int csqchash;
		PR_SwitchQCVM (&cl.qcvm);
		csqchash = strtoul (Info_GetKey (cl.serverinfo, "*csprogs", versionedname, sizeof (versionedname)), NULL, 0);

		q_snprintf (versionedname, MAX_QPATH, "csprogsvers/%x.dat", csqchash);

		// Reuse primary callback admission; native 3D/HUD owners remain unchanged.
		if ((PR_LoadProgs (versionedname, false, PROGHEADER_CRC, pr_csqcbuiltins, pr_csqcnumbuiltins) &&
			 (qcvm->extfuncs.CSQC_DrawHud || qcvm->extfuncs.CSQC_DrawScores || qcvm->extfuncs.CSQC_Ent_Update)) ||
			(PR_LoadProgs ("csprogs.dat", false, PROGHEADER_CRC, pr_csqcbuiltins, pr_csqcnumbuiltins) &&
			 (qcvm->extfuncs.CSQC_DrawHud || qcvm->extfuncs.CSQC_DrawScores || qcvm->extfuncs.CSQC_Ent_Update)) ||
			(PR_LoadProgs ("progs.dat", false, PROGHEADER_CRC, pr_csqcbuiltins, pr_csqcnumbuiltins) &&
			 (qcvm->extfuncs.CSQC_DrawHud || qcvm->extfuncs.CSQC_Ent_Update)))
		{
			qcvm->max_edicts = CLAMP (MIN_EDICTS, (int)max_edicts.value, MAX_EDICTS);
			qcvm->edicts = (edict_t *)Mem_Alloc (qcvm->max_edicts * qcvm->edict_size);
			qcvm->num_edicts = qcvm->reserved_edicts = 1;
			cl_csqc_ad_split_hud = ED_FindFunction ("Hud_DrawSBar4a") && ED_FindFunction ("Hud_DrawSBar4b");
			cl_csqc_hrot_split_hud = ED_FindFunction ("Hud_DrawModernLeft") &&
				ED_FindFunction ("Hud_DrawModernCenter") && ED_FindFunction ("Hud_DrawModernRight") &&
				VR_ProgsIdentityCurrent ()->family == VR_PROGS_FAMILY_HROT;
#if defined(DEBUG) || defined(_DEBUG)
			// set debug fiels for all max_edicts
			for (int i = 0; i < qcvm->max_edicts; i++)
			{
				edict_t *e = EDICT_NUM_NO_CHECK (i);
				e->qcvm_owner = qcvm;
				e->edict_ptr = e;
				e->edict_num = i;
			}
#endif
			if (!qcvm->extfuncs.CSQC_DrawHud && !qcvm->extfuncs.CSQC_DrawScores && !qcvm->extfuncs.CSQC_Ent_Update)
			{ // No admitted entry points; abort entirely!
				PR_ClearProgs (qcvm);
				PR_SwitchQCVM (NULL);
				return;
			}

			qcvm->GetModel = CL_ModelForIndex;
			// set a few globals, if they exist
			if (qcvm->extglobals.maxclients)
				*qcvm->extglobals.maxclients = cl.maxclients;
			pr_global_struct->time = cl.time;
			pr_global_struct->mapname = PR_SetEngineString (cl.mapname);
			pr_global_struct->total_monsters = cl.statsf[STAT_TOTALMONSTERS];
			pr_global_struct->total_secrets = cl.statsf[STAT_TOTALSECRETS];
			pr_global_struct->deathmatch = cl.gametype;
			pr_global_struct->coop = (cl.gametype == GAME_COOP) && cl.maxclients != 1;
			if (qcvm->extglobals.player_localnum)
				*qcvm->extglobals.player_localnum = cl.viewentity - 1; // this is a guess, but is important for scoreboards.

			// set a few worldspawn fields too
			qcvm->edicts->v.solid = SOLID_BSP;
			qcvm->edicts->v.modelindex = 1;
			qcvm->edicts->v.model = PR_SetEngineString (cl.worldmodel->name);
			VectorCopy (cl.worldmodel->mins, qcvm->edicts->v.mins);
			VectorCopy (cl.worldmodel->maxs, qcvm->edicts->v.maxs);
			qcvm->edicts->v.message = PR_SetEngineString (cl.levelname);

			// and call the init function... if it exists.
			qcvm->worldmodel = cl.worldmodel;
			SV_ClearWorld ();
			if (qcvm->extfuncs.CSQC_Init)
			{
				int maj = (int)VKQUAKE_VERSION;
				int min = (VKQUAKE_VERSION - maj) * 100;
				G_FLOAT (OFS_PARM0) = false;
				G_INT (OFS_PARM1) = PR_SetEngineString ("vkQuake");
				G_FLOAT (OFS_PARM2) = 10000 * maj + 100 * (min) + VKQUAKE_VER_PATCH;
				PR_ExecuteProgram (qcvm->extfuncs.CSQC_Init);
			}
			// Prespawn is appended by the frame owner before the reliable enable retry.
			cl.csqc_enable_pending = qcvm->extfuncs.CSQC_Ent_Update != 0;
		}
		else
			PR_ClearProgs (qcvm);
		PR_SwitchQCVM (NULL);
	}
}

/*
==================
Host_UpdateSteamStatus

Updates the Steam rich presence status when the map or
player counts change (based on the Ironwail equivalent)
==================
*/
static void Host_UpdateSteamStatus (void)
{
	static double nextupdate = 0.0;
	static char	  lastmap[sizeof (cl.levelname)];
	static int	  lastplayers = -1, lastmaxplayers = -1;
	char		  mapname[sizeof (cl.levelname)];
	int			  players = 0, maxplayers = 0, i;

	if (realtime < nextupdate)
		return;
	nextupdate = realtime + 0.25;

	mapname[0] = '\0';
	if (cls.state == ca_connected && cl.worldmodel)
	{
		// strip Quake color codes and control characters from the level name
		const char *src = cl.levelname;
		size_t		len = 0;
		while (*src && len < sizeof (mapname) - 1)
		{
			char c = *src++ & 0x7f;
			if (c >= 32)
				mapname[len++] = c;
		}
		mapname[len] = '\0';
		if (!mapname[0])
			COM_StripExtension (COM_SkipPath (cl.worldmodel->name), mapname, sizeof (mapname));

		maxplayers = cl.maxclients;
		for (i = 0; i < cl.maxclients; i++)
			if (cl.scores[i].name[0])
				players++;
	}

	if (!strcmp (mapname, lastmap) && players == lastplayers && maxplayers == lastmaxplayers)
		return;
	q_strlcpy (lastmap, mapname, sizeof (lastmap));
	lastplayers = players;
	lastmaxplayers = maxplayers;

	if (!mapname[0])
		Steam_SetStatus_Menu ();
	else if (maxplayers > 1)
		Steam_SetStatus_Multiplayer (players, maxplayers, mapname);
	else
		Steam_SetStatus_SinglePlayer (mapname);
}

/*
==================
Host_Frame

Runs all active servers
==================
*/
static void _Host_Frame (double time)
{
	static double accumtime = 0;
	static double time1 = 0;
	static double time2 = 0;
	static double time3 = 0;
	double		  pass1, pass2, pass3;

	if (setjmp (host_abortserver))
	{
		SCR_AbortXRFrame ();
		return; // something bad happened, or the server disconnected
	}

	// Completion is independent of server physics and frame throttling.
	Host_SavegamePoll ();
	// keep the random time dependent
	COM_Rand ();

	// decide the simulation time
	accumtime += host_netinterval ? CLAMP (0, time, 0.2) : 0; // for renderer/server isolation
	if (!Host_FilterTime (time))
		return; // don't run too fast, or packets will flood out

	if (host_speeds.value)
		time3 = Sys_DoubleTime ();

	if (!isDedicated)
	{
		AddonCatalog_Poll ();
		// get new key events
		Key_UpdateForDest ();
		IN_UpdateInputMode ();
		Sys_SendKeyEvents ();

		// allow mice or other external controllers to add commands
		IN_Commands ();
		// Consume the last completed XR action sample before native bindings
		// are executed. Keep runtime waits and pose location on the XR owner.
		VR_InputCommands (GL_OpenXRFrame ());

		// handle mouse interaction with the console (selection, links)
		Con_UpdateMouseState ();
	}

	// check the stdin for commands (dedicated servers)
	Host_GetConsoleCommands ();

	// process console commands
	Cbuf_Execute ();
	CL_ServerModDownload_Frame ();
	CL_AutoReconnectFrame ();
	if (host_framecount == 0)
		SCR_EndStartupLoadingPlaque ();

	NET_Poll ();

	if (cl.sendprespawn && cls.signon_reply_pending != CL_SIGNON_REPLY_NAME)
	{
		cl.sendprespawn = false;
		CL_LoadCSProgs ();
		CL_RequestPrespawn ();
		vid.recalc_refdef = true;
	}

	CL_AccumulateCmd ();
	M_UpdateMouse ();

	// Run the server+networking (client->server->client), at a different rate from everyt
	qboolean private_move_sent = false;
	while ((host_netinterval == 0) || (accumtime >= host_netinterval))
	{
		double realframetime = host_frametime;
		if (host_netinterval && isDedicated == 0)
		{
			if (sv.active)
			{
				if (listening)
				{
					host_frametime = q_min (accumtime, 0.017);
				}
				else
				{
					host_frametime = host_netinterval;
				}
			}
			else
			{
				host_frametime = accumtime;
			}

			accumtime -= host_frametime;
			host_frametime *= VR_WeaponMenu_TimeScale ();
			if (host_timescale.value > 0)
				host_frametime *= host_timescale.value;
			else if (host_framerate.value)
				host_frametime = host_framerate.value;
		}

		// Preserve donor server catch-up, but sample private client duration only
		// once per rendered frame, matching the inherited paced sender.
		if (cl.protocol_qsvr != QSVR_PROTOCOL_PINNED || !private_move_sent)
		{
			CL_SendCmd ();
			private_move_sent = true;
		}
		if (sv.active)
		{
			PR_SwitchQCVM (&sv.qcvm);
			Host_ServerFrame ();
			PR_SwitchQCVM (NULL);
		}
		host_frametime = realframetime;
		Cbuf_Waited ();

		if (host_netinterval == 0 || isDedicated)
			break;
	}

	if (cl.qcvm.progs)
	{
		PR_SwitchQCVM (&cl.qcvm);
		pr_global_struct->frametime = host_frametime;
		SV_Physics ();
		PR_SwitchQCVM (NULL);
	}

	// fetch results from server
	if (cls.state == ca_connected)
		CL_ReadFromServer ();

	// update video
	if (host_speeds.value)
		time1 = Sys_DoubleTime ();

	SCR_UpdateScreen (true);

	CL_RunParticles (); // johnfitz -- seperated from rendering

	if (host_speeds.value)
		time2 = Sys_DoubleTime ();

	// update audio
	BGM_Update (); // adds music raw samples and/or advances midi driver
	if (cls.signon == SIGNONS)
	{
		S_Update (r_origin, vpn, vright, vup);
		CL_DecayLights ();
	}
	else if (!isDedicated)
		S_Update (vec3_origin, vec3_origin, vec3_origin, vec3_origin);

	CDAudio_Update ();

	Host_UpdateSteamStatus ();

	if (host_speeds.value)
	{
		pass1 = (time1 - time3) * 1000;
		time3 = Sys_DoubleTime ();
		pass2 = (time2 - time1) * 1000;
		pass3 = (time3 - time2) * 1000;
		Con_Printf ("%5.2f tot %5.2f server %5.2f gfx %5.2f snd\n", pass1 + pass2 + pass3, pass1, pass2, pass3);
	}

	host_framecount++;
}

void Host_Frame (double time)
{
	double		  time1, time2;
	static double timetotal;
	static int	  timecount;
	int			  i, c, m;

	if (!serverprofile.value)
	{
		_Host_Frame (time);
		return;
	}

	time1 = Sys_DoubleTime ();
	_Host_Frame (time);
	time2 = Sys_DoubleTime ();

	timetotal += time2 - time1;
	timecount++;

	if (timecount < 1000)
		return;

	m = timetotal * 1000 / timecount;
	timecount = 0;
	timetotal = 0;
	c = 0;
	for (i = 0; i < svs.maxclients; i++)
	{
		if (svs.clients[i].active)
			c++;
	}

	Con_Printf ("serverprofile: %2i clients %2i msec\n", c, m);
}

/*
====================
Tests_Init
====================
*/
static void Tests_Init ()
{
#ifdef _DEBUG
	Cmd_AddCommand ("test_hash_map", TestHashMap_f);
	Cmd_AddCommand ("test_gl_heap", GL_HeapTest_f);
	Cmd_AddCommand ("test_tasks", TestTasks_f);
#endif
}

qboolean Host_IsSteamFrame (void)
{
#if defined(__linux__) && defined(__aarch64__)
	static int frame = -1;
	if (frame < 0)
	{
		FILE *f = fopen ("/etc/os-release", "r");
		char line[256];
		frame = 0;
		if (f)
		{
			while (fgets (line, sizeof (line), f))
				if (!strncmp (line, "ID=steamos", 10) || !strncmp (line, "ID=\"steamos\"", 12))
					frame = 1;
			fclose (f);
		}
	}
	return frame == 1;
#else
	return false;
#endif
}

/* Mobile-class GPU in a headset: maximum frame rate over effects. These become
 * the defaults (so "reset to defaults" keeps them); saved configs still win. */
static void Host_ApplyPlatformDefaults (void)
{
	static const char *const frame_defaults[][2] = {
		{"r_dynamic", "0"},	   {"r_rtshadows", "0"}, {"r_ssao", "0"},
		{"vid_fsaa", "0"},	   {"r_particles", "1"}, {"r_waterwarp", "0"},
	};
	if (!Host_IsSteamFrame ())
		return;
	for (size_t i = 0; i < countof (frame_defaults); ++i)
	{
		cvar_t *var = Cvar_FindVar (frame_defaults[i][0]);
		if (!var)
			continue;
		Cvar_SetQuick (var, frame_defaults[i][1]);
		/* Make it the default too, so "reset to defaults" keeps it. */
		if (var->default_string)
			Mem_Free ((void *)var->default_string);
		var->default_string = q_strdup (frame_defaults[i][1]);
	}
	Con_Printf ("Steam Frame detected: performance defaults applied.\n");
}

/*
====================
Host_Init
====================
*/
void Host_Init (void)
{
	com_argc = host_parms->argc;
	com_argv = host_parms->argv;

	Mem_Init ();
	Tasks_Init ();
	Cbuf_Init ();
	Cmd_Init ();
	LOG_Init (host_parms);
	Cvar_Init (); // johnfitz
	COM_Init ();
	COM_InitFilesystem ();
	Host_InitLocal ();
	W_LoadWadFile (); // johnfitz -- filename is now hard-coded for honesty
	if (cls.state != ca_dedicated)
	{
		Key_Init ();
		Con_Init ();
	}
	PR_Init ();
	Mod_Init ();
	NET_Init ();
	ModTransfer_Init ();
	SV_Init ();

#if defined(DEBUG) || defined(_DEBUG)
	const char *build_str_suffix = "(DEBUG build)";
#else
	const char *build_str_suffix = "";
#endif

	Con_Printf ("Exe: %s %s %s\n", __TIME__, __DATE__, build_str_suffix);

	if (cls.state != ca_dedicated)
	{
		host_colormap = (byte *)COM_LoadFile ("gfx/colormap.lmp", NULL);
		if (!host_colormap)
			Sys_Error ("Couldn't load gfx/colormap.lmp");

		V_Init ();
		Chase_Init ();
		M_Init ();
		AddonCatalog_Init ();
		GameUpdate_Init ();
		ExtraMaps_Init (); // johnfitz
		M_CheckMods ();
		Modlist_Init ();  // johnfitz
		DemoList_Init (); // ericw
		SaveList_Init ();
		SkyList_Init ();
		VID_Init ();
		IN_Init ();
		VR_InputInit ();
		TexMgr_Init (); // johnfitz
		Draw_Init ();
		SCR_Init ();
		R_Init ();
		S_Init ();
		CDAudio_Init ();
		BGM_Init ();
		Sbar_Init ();
		CL_Init ();
		Tests_Init ();
	}

	PScript_InitParticles ();
	LOC_Init (); // for 2021 rerelease support.

	host_initialized = true;
	Con_Printf ("\n========= Quake Initialized =========\n\n");

	if (!COM_CheckParm ("-nomapchecks") && Sys_IsStartedFromMapEditor ())
	{
		Con_Printf ("Level editing environment detected, enabling map_checks\n(pass -nomapchecks or set map_checks to 0 to disable)\n");
		Cvar_SetValueQuick (&map_checks, 1.f);
	}

	// the folder from the selection dialog is only remembered now,
	// with the game data proven to actually work
	COM_WriteSelectedBaseDir ();

	if (cls.state != ca_dedicated)
		Host_ApplyPlatformDefaults ();

	if (cls.state != ca_dedicated)
	{
		// 2026 update compat: enable scr_usekfont (for word wrapping) in case mg3 is used with original id1 data.
		Cvar_SetValueQuick (&scr_usekfont, mg3 ? 1.0f : 0.0f);
		Cbuf_InsertText ("exec quake.rc\n");
		// johnfitz -- in case the vid mode was locked during vid_init, we can unlock it now.
		// note: two leading newlines because the command buffer swallows one of them.
		Cbuf_AddText ("\n\nvid_unlock\n");
		Cmd_QueuePostConfig ();
		VR_InputConfigsPending ();
		Cbuf_AddText ("vr_configs_executed\n");
	}

	if (cls.state == ca_dedicated)
	{
		Cbuf_AddText ("exec autoexec.cfg\n");
		Cbuf_AddText ("stuffcmds\n");
		Cmd_QueuePostConfig ();
		Cbuf_Execute ();
		if (!sv.active)
			Cbuf_AddText ("map start\n");
	}
}

/*
===============
Host_Shutdown

FIXME: this is a callback from Sys_Quit and Sys_Error.  It would be better
to run quit through here before the final handoff to the sys code.
===============
*/
void Host_Shutdown (void)
{
	assert (!Tasks_IsWorker ());
	static qboolean isdown = false;

	if (isdown)
	{
		printf ("recursive shutdown\n");
		return;
	}
	isdown = true;
	Host_SavegameDrain ();

	// keep Con_Printf from trying to update the screen
	scr_disabled_for_loading = true;

	Host_WriteConfiguration ();
	if (cls.state != ca_dedicated)
	{
		GameUpdate_Shutdown ();
		AddonCatalog_Shutdown ();
	}
	ModTransfer_Shutdown ();

	NET_Shutdown ();

	if (cls.state != ca_dedicated)
	{
		if (con_initialized)
			History_Shutdown ();
		ExtraMaps_ShutDown ();
		BGM_Shutdown ();
		CDAudio_Shutdown ();
		S_Shutdown ();
		IN_Shutdown ();
		VID_Shutdown ();
	}

	Steam_Shutdown ();

	LOG_Close ();

	LOC_Shutdown ();
}
