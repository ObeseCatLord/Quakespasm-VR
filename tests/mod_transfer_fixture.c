/* Server and client of the mod download protocol against each other through a
 * relay that loses, delays, duplicates, reorders and damages packets. */
#include "../Quake/dir_util.c"
#include "../Quake/mod_transfer.c"
#include "../Quake/miniz.c"
#undef NDEBUG
#include <assert.h>
#include <poll.h>
#include <ftw.h>

qboolean isDedicated = false;
char com_basedirs[MAX_BASEDIRS][MAX_OSPATH];
char com_basedir[MAX_OSPATH];
int com_numbasedirs = 1;
int net_hostport = 26000;
static char game[64] = "testmod";
static char write_root[MAX_OSPATH];

void Cvar_RegisterVariable (cvar_t *var) { var->value = atof (var->string); }
const char *COM_GetGameNames (qboolean full) { return game; }
const char *COM_GetWriteRoot (void) { return write_root; }
qboolean COM_IsPlayableGameDir (const char *directory)
{
	char path[MAX_OSPATH];
	snprintf (path, sizeof (path), "%s/pak0.pak", directory);
	return Dir_Exists (path);
}
qboolean COM_IsSafeGameDirName (const char *g)
{
	return *g && strlen (g) < MAX_QPATH && !strstr (g, "..") && !strpbrk (g, "/\\:;\" ");
}
double Sys_DoubleTime (void) { return SDL_GetPerformanceCounter () / (double)SDL_GetPerformanceFrequency (); }
FILE *Sys_fopen (const char *path, const char *mode)
{
	if (strchr (mode, 'w')) Dir_CreateParents (path);
	return fopen (path, mode);
}
int Sys_fseek (FILE *f, qfileofs_t o, int w) { return fseeko (f, o, w); }
int Sys_remove (const char *p) { return remove (p); }
int Sys_rename (const char *a, const char *b) { return rename (a, b); }
int Sys_FileType (const char *path)
{
	struct stat st;
	return stat (path, &st) ? FS_ENT_NONE : S_ISDIR (st.st_mode) ? FS_ENT_DIRECTORY : FS_ENT_FILE;
}
int q_strcasecmp (const char *a, const char *b) { return strcasecmp (a, b); }
int q_strncasecmp (const char *a, const char *b, size_t n) { return strncasecmp (a, b, n); }
int q_snprintf (char *s, size_t n, const char *f, ...)
{
	va_list a; va_start (a, f); int r = vsnprintf (s, n, f, a); va_end (a); return r;
}
size_t q_strlcpy (char *d, const char *s, size_t n)
{
	size_t l = strlen (s);
	if (n) { size_t c = l < n - 1 ? l : n - 1; memcpy (d, s, c); d[c] = 0; }
	return l;
}
size_t q_strlcat (char *d, const char *s, size_t n) { size_t l = strlen (d); return l + q_strlcpy (d + l, s, n > l ? n - l : 0); }

/* ---- game server main loop and relay ---- */
static int server_socket, relay_socket, relay_out;
static struct sockaddr_in server_address, relay_address, client_address;
static int loss, damage, duplicate, delay_ms, jitter_ms, stall_ms;
static double line_rate; /* bytes per second towards the client, 0 = no limit */
static mt_atomic_t stop;
static double worst_frame;
static long served;

static int Bind (struct sockaddr_in *a)
{
	int s = socket (AF_INET, SOCK_DGRAM | SOCK_NONBLOCK, 0), size = 4 << 20;
	socklen_t l = sizeof (*a);
	setsockopt (s, SOL_SOCKET, SO_RCVBUF, &size, sizeof (size));
	memset (a, 0, sizeof (*a));
	a->sin_family = AF_INET;
	a->sin_addr.s_addr = htonl (INADDR_LOOPBACK);
	assert (!bind (s, (struct sockaddr *)a, sizeof (*a)) && !getsockname (s, (struct sockaddr *)a, &l));
	return s;
}

static int ServerLoop (void *unused)
{
	while (!SDL_GetAtomicInt (&stop))
	{
		byte data[2048];
		struct qsockaddr from;
		socklen_t l = sizeof (from);
		int n;
		double start = Sys_DoubleTime (), took;
		if (stall_ms) { SDL_Delay (stall_ms); stall_ms = 0; start = Sys_DoubleTime (); }
		while (memset (&from, 0, sizeof (from)), l = sizeof (from), (n = recvfrom (server_socket, data, sizeof (data), 0, (struct sockaddr *)&from, &l)) > 0)
			ModTransfer_ServerPacket (server_socket, &from, data, n);
		took = Sys_DoubleTime () - start;
		if (took > worst_frame) worst_frame = took;
		SDL_Delay (13);
	}
	return 0;
}

typedef struct { double when; int length, to_client; byte data[1400]; } held_t;
static int RelayLoop (void *unused)
{
	static held_t held[8192];
	int count = 0;
	double line = 0;
	unsigned int seed = 7;
	while (!SDL_GetAtomicInt (&stop))
	{
		struct pollfd p[2] = {{relay_socket, POLLIN}, {relay_out, POLLIN}};
		poll (p, 2, 1);
		for (int side = 0; side < 2; ++side)
			for (;;)
			{
				byte data[1400];
				socklen_t l = sizeof (client_address);
				int n = side ? recv (relay_out, data, sizeof (data), 0) : recvfrom (relay_socket, data, sizeof (data), 0, (struct sockaddr *)&client_address, &l);
				if (n <= 0) break;
				if (side) served += n;
				if ((int)(rand_r (&seed) % 1000) < loss) continue;
				for (int copy = (int)(rand_r (&seed) % 1000) < duplicate ? 2 : 1; copy-- && count < 8192;)
				{
					held_t *h = &held[count++];
					h->length = n; h->to_client = side;
					memcpy (h->data, data, n);
					if ((int)(rand_r (&seed) % 1000) < damage) h->data[12 + rand_r (&seed) % (n - 12)] ^= 0x41;
					h->when = Sys_DoubleTime () + (delay_ms + (jitter_ms ? rand_r (&seed) % jitter_ms : 0)) / 1000.0;
					if (side && line_rate)
					{
						line = q_max (line, Sys_DoubleTime ()) + n / line_rate;
						if (line - Sys_DoubleTime () > 0.4) { --count; line -= n / line_rate; continue; } /* full buffer */
						h->when += line - Sys_DoubleTime ();
					}
				}
			}
		double now = Sys_DoubleTime ();
		int kept = 0;
		for (int i = 0; i < count; ++i)
		{
			if (held[i].when > now) { if (kept != i) held[kept] = held[i]; ++kept; continue; }
			if (held[i].to_client) sendto (relay_socket, held[i].data, held[i].length, 0, (struct sockaddr *)&client_address, sizeof (client_address));
			else sendto (relay_out, held[i].data, held[i].length, 0, (struct sockaddr *)&server_address, sizeof (server_address));
		}
		count = kept;
	}
	return 0;
}

/* ---- helpers ---- */
static char base[256];
static void Make (const char *path, size_t size, unsigned int seed)
{
	char full[1024];
	snprintf (full, sizeof (full), "%s/%s", base, path);
	FILE *f = Sys_fopen (full, "wb");
	assert (f);
	for (size_t i = 0; i < size; ++i) { seed = seed * 1103515245 + 12345; fputc (seed >> 16, f); }
	assert (!fclose (f));
}
static void Text (const char *path, const char *text)
{
	char full[1024];
	snprintf (full, sizeof (full), "%s/%s", base, path);
	FILE *f = Sys_fopen (full, "wb");
	assert (f && fputs (text, f) >= 0 && !fclose (f));
}
static qboolean Same (const char *a, const char *b)
{
	char command[2100];
	snprintf (command, sizeof (command), "cmp -s '%s/%s' '%s/%s'", base, a, base, b);
	return !system (command);
}
static qboolean Have (const char *path)
{
	char full[1024];
	snprintf (full, sizeof (full), "%s/%s", base, path);
	return !access (full, F_OK);
}
static void UseServer (void) { com_numbasedirs = 1; snprintf (com_basedirs[0], MAX_OSPATH, "%s/server", base); ModTransfer_ServerStart (); }
static modtransfer_info_t Run (const char *expected, double timeout, double cancel_after)
{
	modtransfer_info_t info;
	char address[64];
	double start = Sys_DoubleTime ();
	snprintf (address, sizeof (address), "127.0.0.1:%d", ntohs (relay_address.sin_port));
	com_numbasedirs = 2;
	snprintf (com_basedirs[0], MAX_OSPATH, "%s/client/mods", base);
	snprintf (com_basedirs[1], MAX_OSPATH, "%s/client", base);
	assert (ModTransfer_Start (address, expected, timeout));
	for (;;)
	{
		ModTransfer_GetInfo (&info);
		assert (info.bytes_done <= info.bytes_total);
		if (info.state == MODTRANSFER_NEEDED) ModTransfer_Proceed ();
		if (info.state == MODTRANSFER_FINISHED) break;
		if (cancel_after && info.bytes_done > cancel_after) break;
		assert (Sys_DoubleTime () - start < 60);
		SDL_Delay (2);
	}
	ModTransfer_Cancel ();
	printf ("  result %d in %.2f s: %s, %llu bytes %s\n", info.result, Sys_DoubleTime () - start, info.game, (unsigned long long)info.bytes_total, info.message);
	return info;
}
static void Wipe (const char *path)
{
	char full[1024];
	snprintf (full, sizeof (full), "%s/%s", base, path);
	if (Dir_Exists (full)) assert (Dir_RemoveTree (full));
}

/* A list that names a dangerous path must be rejected as a whole. */
static void TestPaths (void)
{
	static const char *const bad[] = {"../x.pak", "/etc/x.pak", "a/../../x.pak", "C:/x.pak", "x.exe", "x.dll", "x.so", "autoexec.cfg",
		"config.cfg", CONFIG_NAME, "sub/config.cfg", "a\\b.pak", "con.pak", ".hidden/x.pak", "maps/.x.bsp", "save.sav", "demo.dem",
		"log.log", "shot.png", "screenshots/x.png", "notes.txt", "x.pak.", "", "maps//x.bsp", "x.sh", "x.bat", "x.qc"};
	static const char *const good[] = {"pak0.pak", "maps/a b.bsp", "progs.dat", "csprogs.dat", "gfx/env/sky_up.tga", "sound/x.wav", "quake.rc", "mapdb.json"};
	for (size_t i = 0; i < countof (bad); ++i)
	{
		mt_file_t file = {(char *)bad[i]};
		mt_list_t list = {&file, 1, 1}, read;
		size_t size;
		byte *data = MT_WriteList (&list, &size);
		if (MT_ReadList (data, size, &read)) { printf ("accepted %s\n", bad[i]); assert (0); }
		free (data);
	}
	for (size_t i = 0; i < countof (good); ++i) assert (MT_PathAllowed (good[i]));
	/* Every truncation and single-byte change is either rejected or safe. */
	mt_file_t files[3] = {{"maps/a.bsp", 0, 10}, {"pak0.pak", 0, 20}, {"sound/b.wav", 0, 30}};
	mt_list_t list = {files, 3, 3}, read;
	size_t size;
	byte *data = MT_WriteList (&list, &size);
	assert (MT_ReadList (data, size, &read) && read.count == 3);
	MT_FreeList (&read);
	for (size_t cut = 0; cut < size; ++cut) { byte *c = malloc (cut + 1); memcpy (c, data, cut); assert (!MT_ReadList (c, cut, &read)); free (c); }
	for (size_t at = 0; at < size; ++at)
		for (int bit = 0; bit < 8; ++bit)
		{
			data[at] ^= 1 << bit;
			if (MT_ReadList (data, size, &read))
			{
				for (int i = 0; i < read.count; ++i) assert (MT_PathAllowed (read.files[i].path));
				MT_FreeList (&read);
			}
			data[at] ^= 1 << bit;
		}
	free (data);
	assert (!MT_IsSafeGame ("../x") && !MT_IsSafeGame (".ssh") && !MT_IsSafeGame ("") && MT_IsSafeGame ("ad_v1.80"));
}

static void Garbage (void)
{
	unsigned int seed = 3;
	int s = socket (AF_INET, SOCK_DGRAM, 0);
	for (int i = 0; i < 20000; ++i)
	{
		byte data[1300];
		int n = 10 + rand_r (&seed) % 1200;
		for (int c = 0; c < n; ++c) data[c] = rand_r (&seed);
		MT_PutHeader (data, rand_r (&seed) % 8);
		sendto (s, data, n, 0, (struct sockaddr *)&server_address, sizeof (server_address));
		if (!(i % 200)) SDL_Delay (1);
	}
	close (s);
}

int main (int argc, char **argv)
{
	modtransfer_info_t info;
	snprintf (base, sizeof (base), "%s/mod-transfer-XXXXXX", getcwd (write_root, sizeof (write_root)));
	setvbuf (stdout, NULL, _IOLBF, 0);
	assert (mkdtemp (base));
	snprintf (write_root, sizeof (write_root), "%s/client", base);
	mkdir (write_root, 0777);
	TestPaths ();

	Make ("server/testmod/pak0.pak", 5000000, 1);
	Make ("server/testmod/PAK1.PAK", 1200 * 100, 2);
	Make ("server/testmod/progs.dat", 300001, 3);
	Make ("server/testmod/maps/start.bsp", 1048576, 4);
	Make ("server/testmod/maps/empty.ent", 0, 5);
	for (int i = 0; i < 300; ++i) { char n[64]; snprintf (n, sizeof (n), "server/testmod/sound/s%03d.wav", i); Make (n, 100 + i * 7, i); }
	Text ("server/testmod/quake.rc", "exec default.cfg\nexec Mod.cfg\nexec autoexec.cfg\n");
	Text ("server/testmod/mod.cfg", "bind x y\n");
	Text ("server/testmod/server.cfg", "rcon_password secret\n");
	Text ("server/testmod/autoexec.cfg", "rcon_password secret\n");
	Text ("server/testmod/qconsole.log", "x");
	Text ("server/testmod/tool.exe", "x");

	server_socket = Bind (&server_address);
	relay_socket = Bind (&relay_address);
	struct sockaddr_in scratch;
	relay_out = Bind (&scratch);
	ModTransfer_Init ();
	UseServer ();
	SDL_Thread *a = SDL_CreateThread (ServerLoop, "s", NULL), *b = SDL_CreateThread (RelayLoop, "r", NULL);

	puts ("missing mod, clean line");
	info = Run ("", 2, 0);
	assert (!strcmp (info.server_version, QSVR_VERSION));
	assert (info.result == MODTRANSFER_INSTALLED && !info.installed && info.bytes_done == info.bytes_total);
	assert (Same ("server/testmod/pak0.pak", "client/mods/testmod/pak0.pak") && Same ("server/testmod/PAK1.PAK", "client/mods/testmod/PAK1.PAK"));
	assert (Same ("server/testmod/maps/start.bsp", "client/mods/testmod/maps/start.bsp") && Have ("client/mods/testmod/maps/empty.ent"));
	assert (Same ("server/testmod/sound/s299.wav", "client/mods/testmod/sound/s299.wav") && Have ("client/mods/testmod/mod.cfg"));
	assert (!Have ("client/mods/testmod/server.cfg") && !Have ("client/mods/testmod/autoexec.cfg") && !Have ("client/mods/testmod/qconsole.log") && !Have ("client/mods/testmod/tool.exe"));
	assert (!Have ("client/mods/testmod/.complete"));

	puts ("same mod, also beside a folder that only holds settings");
	Text ("client/testmod/config.cfg", "mine\n");
	info = Run ("testmod", 2, 0);
	assert (info.result == MODTRANSFER_MATCH);

	puts ("cosmetic difference");
	Text ("client/mods/testmod/quake.rc", "mine\n");
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_MATCH);

	puts ("different map: separate copy, own files untouched");
	Make ("client/mods/testmod/maps/start.bsp", 1048576, 99);
	served = 0;
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_SERVER_COPY && info.installed && strstr (info.overlay, "/.qsvr-server-mods/testmod-"));
	assert (served < 1400000 && !Same ("server/testmod/maps/start.bsp", "client/mods/testmod/maps/start.bsp"));
	{
		char name[1024];
		snprintf (name, sizeof (name), "%s/maps/start.bsp", info.overlay + strlen (base) + 1);
		assert (Same (name, "server/testmod/maps/start.bsp"));
		snprintf (name, sizeof (name), "%s/pak0.pak", info.overlay + strlen (base) + 1);
		assert (Same (name, "server/testmod/pak0.pak"));
	}
	served = 0;
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_SERVER_COPY && served < 60000);

	puts ("cancel and resume");
	Wipe ("client/mods/testmod"); Wipe ("client/.qsvr-server-mods");
	Run ("", 2, 3000000);
	assert (!Have ("client/mods/testmod"));
	served = 0;
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_INSTALLED && served < 5500000 && Same ("server/testmod/pak0.pak", "client/mods/testmod/pak0.pak"));
	assert (!Have ("client/.qsvr-downloads/testmod-"));

	puts ("bad line: 2% loss, damage, duplicates, 40 ms + jitter");
	Wipe ("client/mods/testmod");
	loss = 20; damage = 10; duplicate = 20; delay_ms = 20; jitter_ms = 8;
	info = Run ("", 5, 0);
	assert (info.result == MODTRANSFER_INSTALLED && Same ("server/testmod/pak0.pak", "client/mods/testmod/pak0.pak"));

	puts ("slow line: 1.5 MB/s, 30 ms");
	Wipe ("client/mods/testmod");
	loss = damage = duplicate = jitter_ms = 0; delay_ms = 15; line_rate = 1500000;
	served = 0;
	info = Run ("", 5, 0);
	assert (info.result == MODTRANSFER_INSTALLED);
	printf ("  resent %.1f%%\n", 100.0 * served / info.bytes_total - 100);
	assert (served < info.bytes_total * 1.25);

	puts ("server stalls for a map change");
	Wipe ("client/mods/testmod");
	line_rate = 0; delay_ms = 1; stall_ms = 3000;
	info = Run ("", 5, 0);
	assert (info.result == MODTRANSFER_INSTALLED);

	puts ("mod changes during the download");
	Wipe ("client/mods/testmod");
	Run ("", 2, 1000000);
	Make ("server/testmod/pak0.pak", 5000000, 11);
	Make ("server/testmod/pak0.pak", 5000100, 12);
	UseServer ();
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_INSTALLED && Same ("server/testmod/pak0.pak", "client/mods/testmod/pak0.pak"));

	puts ("garbage packets");
	Garbage ();
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_MATCH);

	puts ("game announced before the switch");
	q_strlcpy (game, "othermod", sizeof (game));
	Make ("server/othermod/pak0.pak", 1000, 1);
	info = Run ("othermod", 1, 0);
	assert (info.result != MODTRANSFER_INSTALLED || !strcmp (info.game, "othermod"));
	UseServer ();
	info = Run ("othermod", 5, 0);
	assert (info.result == MODTRANSFER_INSTALLED && Have ("client/mods/othermod/pak0.pak"));

	puts ("official game, downloads off, server gone");
	q_strlcpy (game, "hipnotic", sizeof (game));
	Make ("server/hipnotic/pak0.pak", 1000, 1);
	UseServer ();
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_NOT_OFFERED && !Have ("client/mods/hipnotic"));
	q_strlcpy (game, "testmod", sizeof (game));
	UseServer ();
	sv_allowdownload.value = 0;
	Wipe ("client/mods/testmod");
	info = Run ("", 2, 0);
	assert (info.result == MODTRANSFER_NOT_OFFERED && !Have ("client/mods/testmod"));
	sv_allowdownload.value = 1;
	ModTransfer_ServerStop ();
	info = Run ("", 1, 0);
	assert (info.result == MODTRANSFER_NO_REPLY);

	SDL_SetAtomicInt (&stop, 1);
	SDL_WaitThread (a, NULL);
	SDL_WaitThread (b, NULL);
	ModTransfer_ServerForgetSockets ();
	ModTransfer_Shutdown ();
	printf ("longest server frame spent on downloads: %.2f ms\n", worst_frame * 1000);
	assert (Dir_RemoveTree (base));
	puts ("mod transfer fixture passed");
	return 0;
}
