/*
Copyright (C) 1996-2001 Id Software, Inc.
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

// This is enables a simple IP banning mechanism
#define BAN_TEST

#include "quakedef.h"
#include "q_stdinc.h"
#include "arch_def.h"
#include "net_sys.h"
#include "net_defs.h"
#ifdef USE_ICE
#include "ice/ice_quake.h"
#include "net_udp.h"
#endif
#include "net_dgrm.h"
#include "mod_transfer.h"

// these two macros are to make the code more readable
#define sfunc net_landrivers[sock->landriver]
#define dfunc net_landrivers[net_landriverlevel]

static int net_landriverlevel;

/* statistic counters */
static int packetsSent = 0;
static int packetsReSent = 0;
static int packetsReceived = 0;
static int receivedDuplicateCount = 0;
static int shortPacketCount = 0;
static int droppedDatagrams;

// cvars controlling dpmaster support:
// our servers might as well claim to be 'FTE-Quake' servers. this means FTE can see us, we can see FTE (when its pretending to be nq).
// we additionally look for 'DarkPlaces-Quake' servers too, because we can, but most of those servers will be using dpp7 and will (safely) not respond to our
// ccreq_server_info requests. we are not visible to DarkPlaces users - dp does not support fitz666 so that's not a viable option, at least by default, feel
// free to switch the order if you also change sv_protocol back to 15.
cvar_t sv_reportheartbeats = {"sv_reportheartbeats", "0"};
cvar_t sv_heartbeat_interval = {"sv_heartbeat_interval", "300"};
cvar_t sv_public = {"sv_public", "0"};
cvar_t com_protocolname = {"com_protocolname", "FTE-Quake DarkPlaces-Quake"};
cvar_t net_masters[] = {
	{"net_master1", ""},
	{"net_master2", ""},
	{"net_master3", ""},
	{"net_master4", ""},
	{"net_masterextra1", "master.frag-net.com:27950"},
	{"net_masterextra2", "dpmaster.deathmask.net:27950"},
	{"net_masterextra3", "dpmaster.tchr.no:27950"},
	{NULL}};
cvar_t		  rcon_password = {"rcon_password", ""};
extern cvar_t net_messagetimeout;
extern cvar_t net_connecttimeout;

static struct
{
	unsigned int length;
	unsigned int sequence;
	byte		 data[MAX_DATAGRAM];
} packetBuffer;

#define MAX_PENDING_DATAGRAMS 16

typedef struct
{
	qboolean		 valid;
	qsocket_t		*owner; // NULL for a deferred control packet
	unsigned int	 order;
	int			 driver;
	int			 landriver;
	sys_socket_t	 socket;
	struct qsockaddr addr;
	unsigned int	 wire_length;
	byte			 data[NET_DATAGRAMSIZE];
} pending_datagram_t;

static pending_datagram_t pendingDatagrams[MAX_PENDING_DATAGRAMS];
static unsigned int	  pendingDatagramOrder;

static int myDriverLevel;

extern qboolean m_return_onerror;
extern char		m_return_reason[32];
static double	heartbeat_time; // when this is reached, send a heartbeat to all masters.

static char *StrAddr (struct qsockaddr *addr)
{
	static char buf[34];
	byte	   *p = (byte *)addr;
	int			n;

	for (n = 0; n < 16; n++)
		q_snprintf (buf + n * 2, sizeof (buf) - (n * 2), "%02x", *p++);
	return buf;
}

// Both receive APIs share this selector. A changed source port is useful evidence
// only when its packet fits exactly one established virtual connection.
static qboolean Datagram_SameHost (int landriver, struct qsockaddr *a, struct qsockaddr *b)
{
	if (net_landrivers[landriver].AddrCompare (a, b) < 0)
		return false;
#ifdef IPPROTO_IPV6
	if (a->qsa_family == AF_INET6 &&
		((struct sockaddr_in6 *)a)->sin6_scope_id != ((struct sockaddr_in6 *)b)->sin6_scope_id)
		return false;
#endif
	return true;
}

static qboolean Datagram_RebindPacketPlausible (qsocket_t *sock, unsigned int wire_length)
{
	unsigned int header, flags, sequence, payload;

	if (wire_length < NET_HEADERSIZE)
		return false;
	header = BigLong (packetBuffer.length);
	flags = header & ~NETFLAG_LENGTH_MASK;
	header &= NETFLAG_LENGTH_MASK;
	if (header < NET_HEADERSIZE || header > wire_length)
		return false;
	sequence = BigLong (packetBuffer.sequence);
	payload = header - NET_HEADERSIZE;
	if (flags == NETFLAG_UNRELIABLE)
		return payload <= (unsigned int)net_message.maxsize && sequence >= sock->unreliableReceiveSequence &&
			sequence - sock->unreliableReceiveSequence <= 64;
	if (flags == NETFLAG_ACK)
		return header == NET_HEADERSIZE && sock->sendMessageLength > 0 &&
			sequence == sock->ackSequence && sequence == sock->sendSequence - 1;
	if (flags == NETFLAG_DATA || flags == (NETFLAG_DATA | NETFLAG_EOM))
	{
		if (sequence == sock->receiveSequence - 1)
			return sock->receiveSequence != 0; // retransmission after an ACK went to the old port
		if (sequence != sock->receiveSequence)
			return false;
		if (flags & NETFLAG_EOM)
			return sock->receiveMessageLength + payload <= (unsigned int)net_message.maxsize;
		return sock->receiveMessageLength + payload <= sizeof (sock->receiveMessage);
	}
	return false;
}

/* A NAT rebind silences the old port. While the session's current endpoint is
 * still delivering messages, a same-IP packet from another port is a different
 * host behind the same NAT, not a rebind, and must not take the session. */
#define DATAGRAM_REBIND_MIN_SILENCE 1.0

static qboolean Datagram_RebindEchoed (qsocket_t *sock, unsigned int wire_length);

/* Signon is a long, legitimately silent period (map loading). A port change is
 * only considered once the player is in the game; until then the client keeps
 * ACKing the signon stream from its original port or times out as upstream. */
static qboolean Datagram_RebindSessionSpawned (qsocket_t *sock)
{
	for (int i = 0; i < svs.maxclients; i++)
		if (svs.clients[i].netconnection == sock)
			return svs.clients[i].active && svs.clients[i].spawned;
	return false;
}

/* The candidate port must prove it can receive server traffic before it takes
 * the session: the server sends it an unreliable "cmd qsvr_rebind <nonce>"
 * stufftext, which every NetQuake client forwards back as a reliable string
 * command. A spoofed source address never sees the nonce. */
#define DATAGRAM_REBIND_TOKEN		   "qsvr_rebind"
#define DATAGRAM_REBIND_PROBE_INTERVAL 0.1

#if defined(USE_ICE) && defined(_WIN32)
qboolean Sys_RandomBytes (unsigned char *out, int len);
#elif defined(_WIN32)
/* Declared by <stdlib.h> only under _CRT_RAND_S; always exported by the CRT. */
int __cdecl rand_s (unsigned int *value);
#endif

static void Datagram_NewRebindNonce (qsocket_t *sock)
{
	static uint64_t mix = 0x9e3779b97f4a7c15ull;
	byte			bytes[8] = {0};
	qboolean		ok = false;
	uint64_t		value = 0;

#if !defined(_WIN32)
	FILE *random = fopen ("/dev/urandom", "rb");
	if (random)
	{
		ok = fread (bytes, 1, sizeof (bytes), random) == sizeof (bytes);
		fclose (random);
	}
#elif defined(USE_ICE)
	ok = Sys_RandomBytes (bytes, sizeof (bytes));
#else
	{
		unsigned int words[2];
		ok = rand_s (&words[0]) == 0 && rand_s (&words[1]) == 0;
		if (ok)
			memcpy (bytes, words, sizeof (bytes));
	}
#endif
	if (ok)
		memcpy (&value, bytes, sizeof (value));
	// splitmix64 keeps the nonce unpredictable enough when no OS source exists.
	mix += 0x9e3779b97f4a7c15ull ^ (uint64_t)(net_time * 1e6) ^ (uint64_t)(uintptr_t)sock;
	{
		uint64_t z = mix;
		z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
		z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
		value ^= z ^ (z >> 31);
	}
	q_snprintf (sock->rebind_nonce, sizeof (sock->rebind_nonce), "%08x%08x", (unsigned int)(value >> 32), (unsigned int)value);
}

qboolean NET_IsRebindEcho (const char *command)
{
	const size_t length = sizeof (DATAGRAM_REBIND_TOKEN) - 1;
	return command && !q_strncasecmp (command, DATAGRAM_REBIND_TOKEN, length) &&
		(command[length] == '\0' || command[length] == ' ' || command[length] == '\t');
}

/* packetBuffer holds the candidate packet. Only a reliable fragment can carry the
 * echoed string command; it is searched as bytes because a client may batch
 * other reliable commands around it. */
static qboolean Datagram_RebindEchoed (qsocket_t *sock, unsigned int wire_length)
{
	char		   expected[64];
	size_t		   expected_length;
	const byte	  *data = packetBuffer.data;
	unsigned int   header, payload;

	if (!sock->rebind_nonce[0] || wire_length < NET_HEADERSIZE)
		return false;
	header = BigLong (packetBuffer.length);
	if (!(header & NETFLAG_DATA) || (header & NETFLAG_CTL))
		return false;
	header &= NETFLAG_LENGTH_MASK;
	if (header < NET_HEADERSIZE || header > wire_length)
		return false;
	payload = header - NET_HEADERSIZE;
	expected_length = (size_t)q_snprintf (expected, sizeof (expected), DATAGRAM_REBIND_TOKEN " %s", sock->rebind_nonce);
	if (expected_length >= sizeof (expected) || payload < expected_length)
		return false;
	for (unsigned int i = 0; i + expected_length <= payload; i++)
		if (data[i] == (byte)expected[0] && !memcmp (data + i, expected, expected_length))
			return true;
	return false;
}

static void Datagram_SendRebindProbe (qsocket_t *sock, struct qsockaddr *candidate)
{
	struct
	{
		unsigned int length;
		unsigned int sequence;
		byte		 data[64];
	} probe;
	int text_length;

	if (!sock->rebind_nonce[0])
		Datagram_NewRebindNonce (sock);
	if (sock->rebind_probe_time >= 0 && net_time - sock->rebind_probe_time < DATAGRAM_REBIND_PROBE_INTERVAL)
		return;
	sock->rebind_probe_time = net_time;
	probe.data[0] = svc_stufftext;
	text_length = q_snprintf ((char *)probe.data + 1, sizeof (probe.data) - 1, "cmd " DATAGRAM_REBIND_TOKEN " %s\n", sock->rebind_nonce);
	if (text_length <= 0 || text_length + 2 > (int)sizeof (probe.data))
		return;
	probe.length = BigLong (NETFLAG_UNRELIABLE | (NET_HEADERSIZE + 1 + text_length + 1));
	probe.sequence = BigLong (sock->unreliableSendSequence++);
	sfunc.Write (sock->socket, (byte *)&probe, NET_HEADERSIZE + 1 + text_length + 1, candidate);
}

static qsocket_t *Datagram_FindVirtualSocketForPacket (int driver, int landriver, sys_socket_t socket,
	struct qsockaddr *addr, unsigned int wire_length, qboolean *rebind)
{
	qsocket_t *sock, *match = NULL;
	int priority = 0;
	qboolean old_endpoint = false;

	/* Priorities: 4 current endpoint, 3 recent previous endpoint, 2 candidate
	 * port echoing this session's rebind nonce, 1 merely plausible candidate. */

	*rebind = false;
	for (sock = net_activeSockets; sock; sock = sock->next)
	{
		int candidate = 0;
		if (sock->disconnected || !sock->isvirtual || sock->driver != driver ||
			sock->landriver != landriver || sock->socket != socket)
			continue;
		if (net_landrivers[landriver].AddrCompare (addr, &sock->addr) == 0)
			candidate = 4;
		else if (sock->previous_addr_time >= 0 &&
			net_landrivers[landriver].AddrCompare (addr, &sock->previous_addr) == 0)
		{
			old_endpoint = true;
			candidate = net_time - sock->previous_addr_time <= 3.0 ? 3 : 0;
		}
		else if (Datagram_SameHost (landriver, addr, &sock->addr) &&
			net_time - sock->lastMessageTime > DATAGRAM_REBIND_MIN_SILENCE &&
			Datagram_RebindSessionSpawned (sock) &&
			Datagram_RebindPacketPlausible (sock, wire_length))
			candidate = Datagram_RebindEchoed (sock, wire_length) ? 2 : 1;
		if (!candidate || candidate < priority)
			continue;
		if (candidate > priority)
		{
			priority = candidate;
			match = sock;
		}
		else
			match = NULL; // two equally plausible sockets: do not guess
	}
	if (priority <= 2 && old_endpoint)
		match = NULL; // never repurpose a known old port for a different session
	*rebind = priority <= 2 && match != NULL;
	return match;
}

static qboolean Datagram_QueuedPacketOwnerIsActive (pending_datagram_t *packet)
{
	qsocket_t *sock;

	if (!packet->owner || packet->landriver < 0 || packet->landriver >= net_numlandrivers)
		return false;

	for (sock = net_activeSockets; sock; sock = sock->next)
	{
		if (sock != packet->owner)
			continue;
		if (sock->disconnected || !sock->isvirtual)
			return false;
		if (sock->driver != packet->driver || sock->landriver != packet->landriver || sock->socket != packet->socket)
			return false;
		return true; // queued source is reselected after its raw bytes are restored
	}

	return false;
}

static void Datagram_ClearQueuedPackets (void)
{
	memset (pendingDatagrams, 0, sizeof (pendingDatagrams));
	pendingDatagramOrder = 0;
}

static void Datagram_DropQueuedPackets (qsocket_t *sock)
{
	int i;

	for (i = 0; i < MAX_PENDING_DATAGRAMS; i++)
	{
		if (pendingDatagrams[i].valid && pendingDatagrams[i].owner == sock)
			pendingDatagrams[i].valid = false;
	}
}

static void Datagram_QueuePacket (qsocket_t *owner, int driver, int landriver, sys_socket_t socket, struct qsockaddr *addr,
	unsigned int wire_length)
{
	int		  i;
	int		  slot = -1;
	unsigned int oldest_order = 0;

	if (wire_length > sizeof (packetBuffer))
		return;

	for (i = 0; i < MAX_PENDING_DATAGRAMS; i++)
	{
		if (!pendingDatagrams[i].valid)
		{
			slot = i;
			break;
		}
		if (slot < 0 || pendingDatagrams[i].order < oldest_order)
		{
			slot = i;
			oldest_order = pendingDatagrams[i].order;
		}
	}

	pendingDatagrams[slot].valid = true;
	pendingDatagrams[slot].owner = owner;
	pendingDatagrams[slot].order = ++pendingDatagramOrder;
	if (!pendingDatagramOrder)
		pendingDatagramOrder = pendingDatagrams[slot].order = 1;
	pendingDatagrams[slot].driver = driver;
	pendingDatagrams[slot].landriver = landriver;
	pendingDatagrams[slot].socket = socket;
	pendingDatagrams[slot].addr = *addr;
	pendingDatagrams[slot].wire_length = wire_length;
	memcpy (pendingDatagrams[slot].data, &packetBuffer, wire_length);
}

static qboolean Datagram_DequeuePacket (qsocket_t *owner, unsigned int *wire_length, struct qsockaddr *addr)
{
	int i;
	int slot;

	if (!owner->isvirtual)
		return false;

	while (1)
	{
		slot = -1;
		for (i = 0; i < MAX_PENDING_DATAGRAMS; i++)
		{
			if (!pendingDatagrams[i].valid || pendingDatagrams[i].owner != owner)
				continue;
			if (!Datagram_QueuedPacketOwnerIsActive (&pendingDatagrams[i]))
			{
				pendingDatagrams[i].valid = false;
				continue;
			}
			if (slot < 0 || pendingDatagrams[i].order < pendingDatagrams[slot].order)
				slot = i;
		}

		if (slot < 0)
			return false;

		*wire_length = pendingDatagrams[slot].wire_length;
		*addr = pendingDatagrams[slot].addr;
		memcpy (&packetBuffer, pendingDatagrams[slot].data, *wire_length);
		pendingDatagrams[slot].valid = false;
		return true;
	}
}

static qboolean Datagram_DequeueAnyPacket (qsocket_t **owner, sys_socket_t *socket, struct qsockaddr *addr, unsigned int *wire_length)
{
	int i;
	int slot;

	while (1)
	{
		slot = -1;
		for (i = 0; i < MAX_PENDING_DATAGRAMS; i++)
		{
			if (!pendingDatagrams[i].valid || pendingDatagrams[i].driver != net_driverlevel ||
				pendingDatagrams[i].landriver != net_landriverlevel)
				continue;
			if (pendingDatagrams[i].owner && !Datagram_QueuedPacketOwnerIsActive (&pendingDatagrams[i]))
			{
				pendingDatagrams[i].valid = false;
				continue;
			}
			if (slot < 0 || pendingDatagrams[i].order < pendingDatagrams[slot].order)
				slot = i;
		}

		if (slot < 0)
			return false;

		*owner = pendingDatagrams[slot].owner;
		*socket = pendingDatagrams[slot].socket;
		*addr = pendingDatagrams[slot].addr;
		*wire_length = pendingDatagrams[slot].wire_length;
		memcpy (&packetBuffer, pendingDatagrams[slot].data, *wire_length);
		pendingDatagrams[slot].valid = false;
		return true;
	}
}

static qboolean Datagram_QueueIfForAnotherSocket (qsocket_t *sock, struct qsockaddr *addr, unsigned int wire_length)
{
	qsocket_t *other;
	qboolean rebind;

	if (!sock->isvirtual)
		return false;

	other = Datagram_FindVirtualSocketForPacket (sock->driver, sock->landriver, sock->socket, addr, wire_length, &rebind);
	if (other && other != sock)
		Datagram_QueuePacket (other, other->driver, other->landriver, other->socket, addr, wire_length);
	return other != sock; // unmatched or ambiguous packets are discarded by this reader
}

#ifdef BAN_TEST

static struct in_addr banAddr;
static struct in_addr banMask;

static void NET_Ban_f (void)
{
	char addrStr[32];
	char maskStr[32];
	if (cmd_source != src_command)
		return;
	if (!sv.active)
	{
		Con_Printf ("ban: no active server\n");
		return;
	}

	switch (Cmd_Argc ())
	{
	case 1:
		if (banAddr.s_addr != INADDR_ANY)
		{
			strcpy (addrStr, inet_ntoa (banAddr));
			strcpy (maskStr, inet_ntoa (banMask));
			Con_Printf ("Banning %s [%s]\n", addrStr, maskStr);
		}
		else
			Con_Printf ("Banning not active\n");
		break;

	case 2:
		if (q_strcasecmp (Cmd_Argv (1), "off") == 0)
			banAddr.s_addr = INADDR_ANY;
		else
			banAddr.s_addr = inet_addr (Cmd_Argv (1));
		banMask.s_addr = INADDR_NONE;
		break;

	case 3:
		banAddr.s_addr = inet_addr (Cmd_Argv (1));
		banMask.s_addr = inet_addr (Cmd_Argv (2));
		break;

	default:
		Con_Printf ("BAN ip_address [mask]\n");
		break;
	}
}
#endif // BAN_TEST

/*
A reliable message goes out one fragment at a time and the next waits for the
acknowledgement, so a lost fragment or acknowledgement holds up everything
behind it until the resend. That wait used to be a flat second. It now follows
the measured round trip of the connection, between a fifth of a second and the
old second. A resend the peer did not need is recognised by its sequence
number and only acknowledged again.
*/
static cvar_t net_resend_adaptive = {"net_resend_adaptive", "1", CVAR_NONE};

#define NET_RESEND_MIN 0.2
#define NET_RESEND_MAX 1.0

static double Datagram_ResendDelay (const qsocket_t *sock)
{
	if (!net_resend_adaptive.value || sock->reliableRTT <= 0)
		return NET_RESEND_MAX;
	return CLAMP (NET_RESEND_MIN, sock->reliableRTT * 2.0 + 0.1, NET_RESEND_MAX);
}

// call when the fragment in flight is acknowledged, before the next one is sent
static void Datagram_ReliableAcked (qsocket_t *sock)
{
	if (!sock->reliableResent)
	{
		float sample = (float)(net_time - sock->lastSendTime);
		if (sample >= 0 && sample < 2 * NET_RESEND_MAX)
		{
			sample = q_max (sample, 0.001f);
			sock->reliableRTT = sock->reliableRTT > 0 ? sock->reliableRTT + (sample - sock->reliableRTT) * 0.25f : sample;
		}
	}
	sock->reliableResent = false;
}

/*
==============================================================================
Link impairment for local netcode testing

Development aid, off by default. A connecting client can delay, jitter, hold
back in bursts and drop the datagrams of its own connection, so a server and
clients on one machine can reproduce an internet link. It works on raw
datagrams, below sequencing and acknowledgement, exactly as a real link would.
Only a non-dedicated process on its own outgoing connection is affected.

net_fakelag      one-way delay in ms, applied to both directions
net_fakejitter   extra uniform random delay of 0..N ms per datagram
net_fakeloss     percentage of datagrams dropped (both directions)
net_fakeburst    "period_ms,length_ms": every period, inbound datagrams are
                 held for length and then released together (a radio stall)
net_fakestep     "period_ms,extra_ms": inbound delay is extra ms longer during
                 the first half of every period (a route that changes)
net_fakeseed     seed of the generator, so two runs see the same sequence
==============================================================================
*/
static cvar_t net_fakelag = {"net_fakelag", "0", CVAR_NONE};
static cvar_t net_fakejitter = {"net_fakejitter", "0", CVAR_NONE};
static cvar_t net_fakeloss = {"net_fakeloss", "0", CVAR_NONE};
static cvar_t net_fakeburst = {"net_fakeburst", "", CVAR_NONE};
static cvar_t net_fakestep = {"net_fakestep", "", CVAR_NONE};
static cvar_t net_fakeseed = {"net_fakeseed", "1", CVAR_NONE};

typedef struct fakelag_packet_s
{
	struct fakelag_packet_s *next;
	double					 release;
	struct qsockaddr		 addr;
	int						 length;
	byte					 data[1];
} fakelag_packet_t;

typedef struct
{
	fakelag_packet_t *head, *tail;
	double			  last_release;
} fakelag_queue_t;

static fakelag_queue_t fakelag_in, fakelag_out;
static qsocket_t	  *fakelag_owner;
static unsigned int	   fakelag_rng[2];
static float		   fakelag_rng_seed[2];

static qboolean Datagram_FakeLagActive (qsocket_t *sock)
{
	if (isDedicated || sock->isvirtual)
		return false;
	return net_fakelag.value > 0 || net_fakejitter.value > 0 || net_fakeloss.value > 0 || net_fakeburst.string[0] || net_fakestep.string[0];
}

// one generator per direction: the inbound sequence must not depend on how many commands were sent
static float Datagram_FakeLagRandom (int direction)
{
	if (fakelag_rng_seed[direction] != net_fakeseed.value || !fakelag_rng[direction])
	{
		fakelag_rng_seed[direction] = net_fakeseed.value;
		fakelag_rng[direction] = ((unsigned int)net_fakeseed.value * 2654435761u + direction * 40503u) | 1u;
	}
	fakelag_rng[direction] ^= fakelag_rng[direction] << 13;
	fakelag_rng[direction] ^= fakelag_rng[direction] >> 17;
	fakelag_rng[direction] ^= fakelag_rng[direction] << 5;
	return (fakelag_rng[direction] & 0xffffff) / (float)0x1000000;
}

static void Datagram_FakeLagClearQueue (fakelag_queue_t *queue)
{
	while (queue->head)
	{
		fakelag_packet_t *packet = queue->head;
		queue->head = packet->next;
		Mem_Free (packet);
	}
	queue->tail = NULL;
	queue->last_release = 0;
}

static void Datagram_FakeLagReset (qsocket_t *owner)
{
	Datagram_FakeLagClearQueue (&fakelag_in);
	Datagram_FakeLagClearQueue (&fakelag_out);
	fakelag_owner = owner;
}

// returns false when the datagram is lost
static qboolean Datagram_FakeLagEnqueue (fakelag_queue_t *queue, int direction, const byte *data, int length, struct qsockaddr *addr)
{
	fakelag_packet_t *packet;
	double			  now = Sys_DoubleTime ();
	double			  release;
	float			  period_ms = 0, length_ms = 0;

	if (net_fakeloss.value > 0 && Datagram_FakeLagRandom (direction) * 100.0f < net_fakeloss.value)
		return false;
	release = now + q_max (0.0f, net_fakelag.value) / 1000.0;
	if (net_fakejitter.value > 0)
		release += Datagram_FakeLagRandom (direction) * net_fakejitter.value / 1000.0;
	if (direction == 0 && sscanf (net_fakestep.string, "%f%*[ ,]%f", &period_ms, &length_ms) == 2 && period_ms > 0 && length_ms > 0)
	{
		if (fmod (now, period_ms / 1000.0) < period_ms / 2000.0)
			release += length_ms / 1000.0;
	}
	period_ms = length_ms = 0;
	if (direction == 0 && sscanf (net_fakeburst.string, "%f%*[ ,]%f", &period_ms, &length_ms) == 2 && period_ms > 0 && length_ms > 0)
	{
		double period = period_ms / 1000.0;
		double phase = fmod (release, period);
		if (phase < length_ms / 1000.0)
			release += length_ms / 1000.0 - phase;
	}
	// one path: datagrams keep their order
	if (release < queue->last_release)
		release = queue->last_release;
	queue->last_release = release;

	packet = (fakelag_packet_t *)Mem_Alloc (sizeof (*packet) + length);
	packet->next = NULL;
	packet->release = release;
	packet->addr = *addr;
	packet->length = length;
	memcpy (packet->data, data, length);
	if (queue->tail)
		queue->tail->next = packet;
	else
		queue->head = packet;
	queue->tail = packet;
	return true;
}

static void Datagram_FakeLagFlushOut (qsocket_t *sock)
{
	double now = Sys_DoubleTime ();
	while (fakelag_out.head && fakelag_out.head->release <= now)
	{
		fakelag_packet_t *packet = fakelag_out.head;
		fakelag_out.head = packet->next;
		if (!fakelag_out.head)
			fakelag_out.tail = NULL;
		sfunc.Write (sock->socket, packet->data, packet->length, &packet->addr);
		Mem_Free (packet);
	}
}

static int Datagram_WriteLagged (qsocket_t *sock, byte *data, int length, struct qsockaddr *addr)
{
	if (!Datagram_FakeLagActive (sock))
	{
		if (fakelag_owner == sock && fakelag_out.head)
		{
			// impairment switched off: nothing may overtake what is queued
			for (fakelag_packet_t *packet = fakelag_out.head; packet; packet = packet->next)
				packet->release = 0;
			Datagram_FakeLagFlushOut (sock);
		}
		return sfunc.Write (sock->socket, data, length, addr);
	}
	if (fakelag_owner != sock)
		Datagram_FakeLagReset (sock);
	Datagram_FakeLagEnqueue (&fakelag_out, 1, data, length, addr);
	Datagram_FakeLagFlushOut (sock);
	return length;
}

static int Datagram_ReadLagged (qsocket_t *sock, byte *data, int maxlength, struct qsockaddr *addr)
{
	static byte scratch[NET_DATAGRAMSIZE];
	double		now;

	if (fakelag_owner != sock)
	{
		if (!Datagram_FakeLagActive (sock))
			return sfunc.Read (sock->socket, data, maxlength, addr);
		Datagram_FakeLagReset (sock);
	}
	Datagram_FakeLagFlushOut (sock);
	if (Datagram_FakeLagActive (sock))
	{
		for (;;)
		{
			struct qsockaddr from;
			int				 length = sfunc.Read (sock->socket, scratch, sizeof (scratch), &from);
			if (length == -1)
				return -1;
			if (length <= 0)
				break;
			Datagram_FakeLagEnqueue (&fakelag_in, 0, scratch, length, &from);
		}
	}
	else if (!fakelag_in.head)
		return sfunc.Read (sock->socket, data, maxlength, addr);

	now = Datagram_FakeLagActive (sock) ? Sys_DoubleTime () : DBL_MAX;
	if (fakelag_in.head && fakelag_in.head->release <= now && fakelag_in.head->length <= maxlength)
	{
		fakelag_packet_t *packet = fakelag_in.head;
		int				  length = packet->length;
		fakelag_in.head = packet->next;
		if (!fakelag_in.head)
			fakelag_in.tail = NULL;
		memcpy (data, packet->data, length);
		*addr = packet->addr;
		Mem_Free (packet);
		return length;
	}
	return 0;
}

int Datagram_SendMessage (qsocket_t *sock, sizebuf_t *data)
{
	unsigned int packetLen;
	unsigned int dataLen;
	unsigned int eom;

#ifdef DEBUG
	if (data->cursize == 0)
		Sys_Error ("Datagram_SendMessage: zero length message");

	if (data->cursize > NET_MAXMESSAGE)
		Sys_Error ("Datagram_SendMessage: message too big: %u", data->cursize);

	if (sock->canSend == false)
		Sys_Error ("SendMessage: called with canSend == false");
#endif

	memcpy (sock->sendMessage, data->data, data->cursize);
	sock->sendMessageLength = data->cursize;

	sock->max_datagram = sock->pending_max_datagram; // this can apply only at the start of a reliable, to avoid issues with acks if its resized later.

	if (data->cursize <= sock->max_datagram)
	{
		dataLen = data->cursize;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong (packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong (sock->sendSequence++);
	memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	sock->canSend = false;

	if (sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr) == -1)
		return -1;

	sock->lastSendTime = net_time;
	packetsSent++;
	return 1;
}

static int SendMessageNext (qsocket_t *sock)
{
	unsigned int packetLen;
	unsigned int dataLen;
	unsigned int eom;

	if (sock->sendMessageLength <= sock->max_datagram)
	{
		dataLen = sock->sendMessageLength;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong (packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong (sock->sendSequence++);
	memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	sock->sendNext = false;

	if (sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr) == -1)
		return -1;

	sock->lastSendTime = net_time;
	packetsSent++;
	return 1;
}

static int ReSendMessage (qsocket_t *sock)
{
	unsigned int packetLen;
	unsigned int dataLen;
	unsigned int eom;

	if (sock->sendMessageLength <= sock->max_datagram)
	{
		dataLen = sock->sendMessageLength;
		eom = NETFLAG_EOM;
	}
	else
	{
		dataLen = sock->max_datagram;
		eom = 0;
	}
	packetLen = NET_HEADERSIZE + dataLen;

	packetBuffer.length = BigLong (packetLen | (NETFLAG_DATA | eom));
	packetBuffer.sequence = BigLong (sock->sendSequence - 1);
	memcpy (packetBuffer.data, sock->sendMessage, dataLen);

	if (sfunc.Write (sock->socket, (byte *)&packetBuffer, packetLen, &sock->addr) == -1)
		return -1;

	sock->lastSendTime = net_time;
	sock->reliableResent = true;
	packetsReSent++;
	return 1;
}

qboolean Datagram_CanSendMessage (qsocket_t *sock)
{
	if (sock->sendNext)
		SendMessageNext (sock);

	return sock->canSend;
}

qboolean Datagram_CanSendUnreliableMessage (qsocket_t *sock)
{
	return true;
}

int Datagram_SendUnreliableMessage (qsocket_t *sock, sizebuf_t *data)
{
	int packetLen;

#ifdef DEBUG
	if (data->cursize == 0)
		Sys_Error ("Datagram_SendUnreliableMessage: zero length message");

	if (data->cursize > MAX_DATAGRAM)
		Sys_Error ("Datagram_SendUnreliableMessage: message too big: %u", data->cursize);
#endif

	packetLen = NET_HEADERSIZE + data->cursize;

	packetBuffer.length = BigLong (packetLen | NETFLAG_UNRELIABLE);
	packetBuffer.sequence = BigLong (sock->unreliableSendSequence++);
	memcpy (packetBuffer.data, data->data, data->cursize);

	if (Datagram_WriteLagged (sock, (byte *)&packetBuffer, packetLen, &sock->addr) == -1)
		return -1;

	packetsSent++;
	return 1;
}

static void _Datagram_ServerControlPacket (sys_socket_t acceptsock, struct qsockaddr *clientaddr, byte *data, unsigned int length);
#ifdef USE_ICE
static qboolean Datagram_ICEBrokerControl (const byte *data, unsigned int length, struct qsockaddr *address);
/* This entry is called only while the donor's authenticated broker DTLS
 * context is active. Plain UDP signaling is deliberately not accepted. */
void _Datagram_BrokerPacket (byte *data, unsigned int length, sys_socket_t socket, struct qsockaddr *address)
{
	/* The decrypted adapter has no native receive socket. Route only broker
	 * control, whose replies use the authenticated ICE peer, never raw UDP. */
	(void)socket;
	Datagram_ICEBrokerControl (data, length, address);
}

static void Datagram_ICEReply (const void *data, int length)
{
	if (BrokerDTLS_IsAuthenticated ())
		BrokerDTLS_Send (data, length);
}

static qboolean Datagram_ICEBrokerControl (const byte *data, unsigned int length, struct qsockaddr *address)
{
	char *copy, *newline, *cursor, *args[5];
	int argc = 0;
	qboolean handled = false;
	if (!BrokerDTLS_IsAuthenticated () || length <= 4 || length > NET_DATAGRAMSIZE ||
		memchr (data + 4, '\0', length - 4))
		return false;
	copy = (char *)Mem_AllocNonZero (length - 4 + 1);
	if (!copy)
		return false;
	memcpy (copy, data + 4, length - 4);
	copy[length - 4] = '\0';
	newline = strchr (copy, '\n');
	if (!newline || newline == copy || newline - copy >= 256)
		goto done;
	*newline++ = '\0';
	cursor = copy;
	while (*cursor && argc < (int)countof (args))
	{
		while (*cursor == ' ')
			++cursor;
		if (!*cursor)
			break;
		args[argc++] = cursor;
		while (*cursor && *cursor != ' ')
			++cursor;
		if (*cursor)
			*cursor++ = '\0';
	}
	if (argc == 3 && !strcmp (args[0], "ice_offer"))
	{
		SVC_ICE_Offer (args[1], args[2], newline, dfunc.AddrToString (address, false), Datagram_ICEReply);
		handled = true;
	}
	else if (argc == 4 && !strcmp (args[0], "ice_ccand"))
	{
		SVC_ICE_Candidate (args[1], args[2], args[3], newline, Datagram_ICEReply);
		handled = true;
	}
done:
	Mem_Free (copy);
	return handled;
}
#endif


static void Datagram_CommitRebind (qsocket_t *sock, struct qsockaddr *source, qboolean rebind)
{
	if (!rebind)
		return;
	sock->previous_addr = sock->addr;
	sock->previous_addr_time = net_time;
	sock->rebind_nonce[0] = '\0'; // the next port change needs a fresh echo
	sock->rebind_probe_time = -1;
	sock->addr = *source;
	q_strlcpy (sock->trueaddress, sfunc.AddrToString (source, false), sizeof (sock->trueaddress));
	q_strlcpy (sock->maskedaddress, sfunc.AddrToString (source, true), sizeof (sock->maskedaddress));
}

static int Datagram_ProcessPacket (unsigned int length, qsocket_t *sock, struct qsockaddr *source, qboolean rebind,
	qboolean count_stats)
{
	const unsigned int wire_length = length;
	unsigned int flags;
	unsigned int sequence;
	unsigned int count;

	if (length < NET_HEADERSIZE)
	{
		shortPacketCount++;
		return 0;
	}

	length = BigLong (packetBuffer.length);
	flags = length & (~NETFLAG_LENGTH_MASK);
	length &= NETFLAG_LENGTH_MASK;
	if (length < NET_HEADERSIZE || length > wire_length)
	{
		shortPacketCount++;
		return 0;
	}

	if (flags & NETFLAG_CTL)
		return 0; // should only be for OOB packets.

	sequence = BigLong (packetBuffer.sequence);
	packetsReceived++;

	if (rebind && !Datagram_RebindEchoed (sock, wire_length))
	{
		/* Unproven port: nothing it sends is parsed or committed. A reliable
		 * retransmission is still ACKed there (no data is delivered) so a client
		 * whose ACK went to the dead port can send the echo. */
		if ((flags & NETFLAG_DATA) && sock->receiveSequence != 0 && sequence == sock->receiveSequence - 1)
		{
			packetBuffer.length = BigLong (NET_HEADERSIZE | NETFLAG_ACK);
			packetBuffer.sequence = BigLong (sequence);
			sfunc.Write (sock->socket, (byte *)&packetBuffer, NET_HEADERSIZE, source);
			receivedDuplicateCount++;
		}
		Datagram_SendRebindProbe (sock, source);
		return 0;
	}

	if (flags == NETFLAG_UNRELIABLE)
	{
		length -= NET_HEADERSIZE;
		if (length > (unsigned int)net_message.maxsize)
		{
			Con_Printf ("Over-sized unreliable\n");
			return 0;
		}
		if (sequence < sock->unreliableReceiveSequence)
		{
			Con_DPrintf ("Got a stale datagram\n");
			return 0;
		}
		if (sequence != sock->unreliableReceiveSequence)
		{
			count = sequence - sock->unreliableReceiveSequence;
			droppedDatagrams += count;
			Con_DPrintf ("Dropped %u datagram(s)\n", count);
		}
		sock->unreliableReceiveSequence = sequence + 1;
		Datagram_CommitRebind (sock, source, rebind);
		SZ_Clear (&net_message);
		SZ_Write (&net_message, packetBuffer.data, length);

		if (count_stats)
			unreliableMessagesReceived++;
		return 2; // parse the unreliable
	}

	if (flags == NETFLAG_ACK)
	{
		if (sequence != (sock->sendSequence - 1))
		{
			Con_DPrintf ("Stale ACK received\n");
			return 0;
		}
		if (sequence == sock->ackSequence)
		{
			sock->ackSequence++;
			if (sock->ackSequence != sock->sendSequence)
				Con_DPrintf ("ack sequencing error\n");
		}
		else
		{
			Con_DPrintf ("Duplicate ACK received\n");
			return 0;
		}
		Datagram_CommitRebind (sock, source, rebind);
		/* An in-order ACK from the session's endpoint is proof of life. Without it a
		 * client that only ACKs (map loading) looks silent to the rebind heuristic. */
		sock->lastMessageTime = net_time;
		Datagram_ReliableAcked (sock);
		sock->sendMessageLength -= sock->max_datagram;
		if (sock->sendMessageLength > 0)
		{
			memmove (sock->sendMessage, sock->sendMessage + sock->max_datagram, sock->sendMessageLength);
			sock->sendNext = true;
		}
		else
		{
			sock->sendMessageLength = 0;
			sock->canSend = true;
		}
		return 0;
	}

	if (flags == NETFLAG_DATA || flags == (NETFLAG_DATA | NETFLAG_EOM))
	{
		length -= NET_HEADERSIZE;
		if (sequence != sock->receiveSequence &&
			!(sock->receiveSequence != 0 && sequence == sock->receiveSequence - 1))
			return 0;
		if (sequence == sock->receiveSequence &&
			((flags & NETFLAG_EOM) ? sock->receiveMessageLength + length > (unsigned int)net_message.maxsize :
				sock->receiveMessageLength + length > sizeof (sock->receiveMessage)))
		{
			Con_Printf ("Over-sized reliable\n");
			return -1;
		}
		Datagram_CommitRebind (sock, source, rebind);
		packetBuffer.length = BigLong (NET_HEADERSIZE | NETFLAG_ACK);
		packetBuffer.sequence = BigLong (sequence);
		sfunc.Write (sock->socket, (byte *)&packetBuffer, NET_HEADERSIZE, source);

		if (sequence != sock->receiveSequence)
		{
			receivedDuplicateCount++;
			return 0;
		}
		sock->receiveSequence++;

		if (flags & NETFLAG_EOM)
		{
			SZ_Clear (&net_message);
			SZ_Write (&net_message, sock->receiveMessage, sock->receiveMessageLength);
			SZ_Write (&net_message, packetBuffer.data, length);
			sock->receiveMessageLength = 0;

			if (count_stats)
				messagesReceived++;
			return 1; // parse this reliable!
		}

		memcpy (sock->receiveMessage + sock->receiveMessageLength, packetBuffer.data, length);
		sock->receiveMessageLength += length;
		return 0; // still waiting for the eom
	}
	// unknown flags
	Con_DPrintf ("Unknown packet flags\n");
	return 0;
}

static int Datagram_ProcessServerPacket (unsigned int length, qsocket_t *sock, struct qsockaddr *source, qboolean rebind)
{
	const int result = Datagram_ProcessPacket (length, sock, source, rebind, true);
	if (result < 0)
	{
		/* A rejected reliable fragment cannot advance this stream. Retire the
		 * connection instead of accepting repeated retransmits indefinitely. */
		for (int i = 0; i < svs.maxclients; ++i)
		{
			if (svs.clients[i].netconnection != sock)
				continue;
			host_client = &svs.clients[i];
			SV_DropClient (false);
			return result;
		}
		NET_Close (sock);
	}
	else if (result > 0)
		sock->lastMessageTime = net_time;
	return result;
}

qsocket_t *Datagram_GetAnyMessage (void)
{
	qsocket_t		*s;
	qsocket_t		*next;
	struct qsockaddr addr;
	int				 length;
	unsigned int	 queued_length;
	qboolean		 rebind;
	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		sys_socket_t acceptsock;
		sys_socket_t queued_socket;
		if (!dfunc.initialized)
			continue;
		acceptsock = dfunc.listeningSock;
		if (acceptsock == INVALID_SOCKET)
			continue;

		while (Datagram_DequeueAnyPacket (&s, &queued_socket, &addr, &queued_length))
		{
			if (s == NULL)
			{
				_Datagram_ServerControlPacket (queued_socket, &addr, (byte *)&packetBuffer, queued_length);
				continue;
			}

			if (Datagram_FindVirtualSocketForPacket (net_driverlevel, net_landriverlevel, queued_socket,
				&addr, queued_length, &rebind) != s)
				continue;
			if (Datagram_ProcessServerPacket (queued_length, s, &addr, rebind) > 0)
				return s;
		}

		while (1)
		{
			length = dfunc.Read (acceptsock, (byte *)&packetBuffer, NET_DATAGRAMSIZE, &addr);
			if (length == -1 || !length)
			{
				// no more packets, move on to the next.
				break;
			}

			if (length < 4)
				continue;
			if (BigLong (packetBuffer.length) & NETFLAG_CTL)
			{
				_Datagram_ServerControlPacket (acceptsock, &addr, (byte *)&packetBuffer, length);
				continue;
			}

			// Figure out which virtual connection owns this packet, including a
			// uniquely identifiable source-port change.
			s = Datagram_FindVirtualSocketForPacket (net_driverlevel, net_landriverlevel, acceptsock,
				&addr, length, &rebind);
			if (s)
			{
				if (Datagram_ProcessServerPacket (length, s, &addr, rebind) > 0)
					return s;
				continue; // ACK/stale/duplicate traffic belongs to this Quake peer.
			}
#ifdef USE_ICE
			const byte lead = ((byte *)&packetBuffer)[0];
			if (lead < 4 || (lead >= 20 && lead < 64))
				NQICE_ProcessSharedPacket ((byte *)&packetBuffer, length, &addr);
#endif
			// stray packet... ignore it and just try the next
		}
	}
	for (s = net_activeSockets; s; s = next)
	{
		/* SV_DropClient frees s and rewrites s->next into the free list. */
		next = s->next;
		if (s->driver != net_driverlevel)
			continue;
		if (!s->isvirtual)
			continue;

		if (s->sendNext)
			SendMessageNext (s);
		if (!s->canSend)
			if ((net_time - s->lastSendTime) > Datagram_ResendDelay (s))
				ReSendMessage (s);

		if (net_time - s->lastMessageTime > ((!s->ackSequence) ? net_connecttimeout.value : net_messagetimeout.value))
		{ // timed out, kick them
			// FIXME: add a proper challenge rather than assuming spoofers won't fake acks
			int i;
			for (i = 0; i < svs.maxclients; i++)
			{
				if (svs.clients[i].netconnection == s)
				{
					host_client = &svs.clients[i];
					SV_DropClient (false);
					break;
				}
			}
		}
	}

	return NULL;
}

int Datagram_GetMessage (qsocket_t *sock)
{
	unsigned int	 length;
	unsigned int	 wire_length;
	unsigned int	 flags;
	int				 ret = 0;
	struct qsockaddr readaddr;
	unsigned int	 sequence;
	unsigned int	 count;
	qboolean		 from_queue;
	qboolean		 rebind;

	if (!sock->canSend)
		if ((net_time - sock->lastSendTime) > Datagram_ResendDelay (sock))
			ReSendMessage (sock);

	while (1)
	{
		from_queue = Datagram_DequeuePacket (sock, &length, &readaddr);
		if (!from_queue)
		{
			length = (unsigned int)Datagram_ReadLagged (sock, (byte *)&packetBuffer, NET_DATAGRAMSIZE, &readaddr);

			//	if ((rand() & 255) > 220)
			//		continue;

			if (length == 0)
				break;

			if (length == (unsigned int)-1)
			{
				Con_Printf ("Read error\n");
				return -1;
			}

			if (sock->isvirtual && length >= sizeof (unsigned int) && (BigLong (packetBuffer.length) & NETFLAG_CTL))
			{
				Datagram_QueuePacket (NULL, sock->driver, sock->landriver, sock->socket, &readaddr, length);
				continue;
			}

			if (Datagram_QueueIfForAnotherSocket (sock, &readaddr, length))
				continue;

			if (!sock->isvirtual && sfunc.AddrCompare (&readaddr, &sock->addr) != 0)
			{
				Con_Printf ("Stray/Forged packet received\n");
				Con_Printf ("Expected: %s\n", sfunc.AddrToString (&sock->addr, false));
				Con_Printf ("Received: %s\n", sfunc.AddrToString (&readaddr, false));
				continue;
			}
		}
		if (sock->isvirtual)
		{
			if (Datagram_FindVirtualSocketForPacket (sock->driver, sock->landriver, sock->socket,
				&readaddr, length, &rebind) != sock)
				continue;
			ret = Datagram_ProcessPacket (length, sock, &readaddr, rebind, false);
			if (ret)
				break;
			continue;
		}

		if (length < NET_HEADERSIZE)
		{
			shortPacketCount++;
			continue;
		}

		wire_length = length;
		length = BigLong (packetBuffer.length);
		flags = length & (~NETFLAG_LENGTH_MASK);
		length &= NETFLAG_LENGTH_MASK;
		if (length < NET_HEADERSIZE || length > wire_length)
		{
			shortPacketCount++;
			continue;
		}

		if (flags & NETFLAG_CTL)
			continue;

		sequence = BigLong (packetBuffer.sequence);
		packetsReceived++;

		if (flags & NETFLAG_UNRELIABLE)
		{
			if (sequence < sock->unreliableReceiveSequence)
			{
				Con_DPrintf ("Got a stale datagram\n");
				ret = 0;
				break;
			}
			if (sequence != sock->unreliableReceiveSequence)
			{
				count = sequence - sock->unreliableReceiveSequence;
				droppedDatagrams += count;
				Con_DPrintf ("Dropped %u datagram(s)\n", count);
			}
			sock->unreliableReceiveSequence = sequence + 1;

			length -= NET_HEADERSIZE;

			SZ_Clear (&net_message);
			SZ_Write (&net_message, packetBuffer.data, length);

			ret = 2;
			break;
		}

		if (flags & NETFLAG_ACK)
		{
			if (sequence != (sock->sendSequence - 1))
			{
				Con_DPrintf ("Stale ACK received\n");
				continue;
			}
			if (sequence == sock->ackSequence)
			{
				sock->ackSequence++;
				if (sock->ackSequence != sock->sendSequence)
					Con_DPrintf ("ack sequencing error\n");
			}
			else
			{
				Con_DPrintf ("Duplicate ACK received\n");
				continue;
			}
			Datagram_ReliableAcked (sock);
			sock->sendMessageLength -= sock->max_datagram;
			if (sock->sendMessageLength > 0)
			{
				memmove (sock->sendMessage, sock->sendMessage + sock->max_datagram, sock->sendMessageLength);
				sock->sendNext = true;
			}
			else
			{
				sock->sendMessageLength = 0;
				sock->canSend = true;
			}
			continue;
		}

		if (flags & NETFLAG_DATA)
		{
			packetBuffer.length = BigLong (NET_HEADERSIZE | NETFLAG_ACK);
			packetBuffer.sequence = BigLong (sequence);
			sfunc.Write (sock->socket, (byte *)&packetBuffer, NET_HEADERSIZE, &readaddr);

			if (sequence != sock->receiveSequence)
			{
				receivedDuplicateCount++;
				continue;
			}
			sock->receiveSequence++;

			length -= NET_HEADERSIZE;

			if (flags & NETFLAG_EOM)
			{
				if (sock->receiveMessageLength + length > (unsigned int)net_message.maxsize)
				{
					Con_Printf ("Over-sized reliable\n");
					return -1;
				}
				SZ_Clear (&net_message);
				SZ_Write (&net_message, sock->receiveMessage, sock->receiveMessageLength);
				SZ_Write (&net_message, packetBuffer.data, length);
				sock->receiveMessageLength = 0;

				ret = 1;
				break;
			}

			if (sock->receiveMessageLength + length > sizeof (sock->receiveMessage))
			{
				Con_Printf ("Over-sized reliable\n");
				return -1;
			}
			memcpy (sock->receiveMessage + sock->receiveMessageLength, packetBuffer.data, length);
			sock->receiveMessageLength += length;
			continue;
		}
	}

	if (sock->sendNext)
		SendMessageNext (sock);

	return ret;
}

static void PrintStats (qsocket_t *s)
{
	Con_Printf ("canSend = %4u   \n", s->canSend);
	Con_Printf ("sendSeq = %4u   ", s->sendSequence);
	Con_Printf ("recvSeq = %4u   \n", s->receiveSequence);
	Con_Printf ("\n");
}

static void NET_Stats_f (void)
{
	qsocket_t *s;

	if (Cmd_Argc () == 1)
	{
		Con_Printf ("unreliable messages sent   = %i\n", unreliableMessagesSent);
		Con_Printf ("unreliable messages recv   = %i\n", unreliableMessagesReceived);
		Con_Printf ("reliable messages sent     = %i\n", messagesSent);
		Con_Printf ("reliable messages received = %i\n", messagesReceived);
		Con_Printf ("packetsSent                = %i\n", packetsSent);
		Con_Printf ("packetsReSent              = %i\n", packetsReSent);
		Con_Printf ("packetsReceived            = %i\n", packetsReceived);
		Con_Printf ("receivedDuplicateCount     = %i\n", receivedDuplicateCount);
		Con_Printf ("shortPacketCount           = %i\n", shortPacketCount);
		Con_Printf ("droppedDatagrams           = %i\n", droppedDatagrams);
	}
	else if (strcmp (Cmd_Argv (1), "*") == 0)
	{
		for (s = net_activeSockets; s; s = s->next)
			PrintStats (s);
		for (s = net_freeSockets; s; s = s->next)
			PrintStats (s);
	}
	else
	{
		for (s = net_activeSockets; s; s = s->next)
		{
			if (q_strcasecmp (Cmd_Argv (1), s->trueaddress) == 0 || q_strcasecmp (Cmd_Argv (1), s->maskedaddress) == 0)
				break;
		}

		if (s == NULL)
		{
			for (s = net_freeSockets; s; s = s->next)
			{
				if (q_strcasecmp (Cmd_Argv (1), s->trueaddress) == 0 || q_strcasecmp (Cmd_Argv (1), s->maskedaddress) == 0)
					break;
			}
		}

		if (s == NULL)
			return;

		PrintStats (s);
	}
}

// recognize ip:port (based on ProQuake)
static const char *Strip_Port (const char *host)
{
	static char noport[MAX_QPATH];
	/* array size as in Host_Connect_f() */
	char	   *p;
	int			port;

	if (!host || !*host)
		return host;
	q_strlcpy (noport, host, sizeof (noport));
	if ((p = strrchr (noport, ':')) == NULL)
		return host;
	if (strchr (p, ']'))
		return host; //[::] should not be considered port 0
	*p++ = '\0';
	port = atoi (p);
	if (port > 0 && port < 65536 && port != net_hostport)
	{
		net_hostport = port;
		Con_Printf ("Port set to %d\n", net_hostport);
	}
	return noport;
}

static qboolean		testInProgress = false;
static int			testPollCount;
static int			testDriver;
static sys_socket_t testSocket;

static void			 Test_Poll (void *);
static PollProcedure testPollProcedure = {NULL, 0.0, Test_Poll};

static void Test_Poll (void *unused)
{
	struct qsockaddr clientaddr;
	int				 control;
	int				 len;
	char			 name[32];
	char			 address[64];
	int				 colors;
	int				 frags;
	int				 connectTime;

	net_landriverlevel = testDriver;

	while (1)
	{
		len = dfunc.Read (testSocket, net_message.data, net_message.maxsize, &clientaddr);
		if (len < (int)sizeof (int))
			break;

		net_message.cursize = len;

		MSG_BeginReading ();
		control = BigLong (*((int *)net_message.data));
		MSG_ReadLong ();
		if (control == -1)
			break;
		if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
			break;
		if ((control & NETFLAG_LENGTH_MASK) != len)
			break;

		if (MSG_ReadByte () != CCREP_PLAYER_INFO)
			Sys_Error ("Unexpected repsonse to Player Info request\n");

		MSG_ReadByte (); /* playerNumber */
		q_strlcpy (name, MSG_ReadString (), sizeof (name));
		colors = MSG_ReadLong ();
		frags = MSG_ReadLong ();
		connectTime = MSG_ReadLong ();
		q_strlcpy (address, MSG_ReadString (), sizeof (address));

		Con_Printf ("%s\n  frags:%3i  colors:%d %d  time:%d\n  %s\n", name, frags, colors >> 4, colors & 0x0f, connectTime / 60, address);
	}

	testPollCount--;
	if (testPollCount)
	{
		SchedulePollProcedure (&testPollProcedure, 0.1);
	}
	else
	{
		dfunc.Close_Socket (testSocket);
		testInProgress = false;
	}
}

static void Test_f (void)
{
	const char		*host;
	size_t			 n;
	size_t			 maxusers = MAX_SCOREBOARD;
	struct qsockaddr sendaddr;

	if (testInProgress)
		return;

	host = Strip_Port (Cmd_Argv (1));

	if (host && hostCacheCount)
	{
		for (n = 0; n < hostCacheCount; n++)
		{
			if (q_strcasecmp (host, hostcache[n].name) == 0)
			{
				if (hostcache[n].driver != myDriverLevel)
					continue;
				net_landriverlevel = hostcache[n].ldriver;
				maxusers = hostcache[n].maxusers;
				memcpy (&sendaddr, &hostcache[n].addr, sizeof (struct qsockaddr));
				break;
			}
		}

		if (n < hostCacheCount)
			goto JustDoIt;
	}

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;

		// see if we can resolve the host name
		if (dfunc.GetAddrFromName (host, &sendaddr) != -1)
			break;
	}

	if (net_landriverlevel == net_numlandrivers)
	{
		Con_Printf ("Could not resolve %s\n", host);
		return;
	}

JustDoIt:
	testSocket = dfunc.Open_Socket (0);
	if (testSocket == INVALID_SOCKET)
		return;

	testInProgress = true;
	testPollCount = 20;
	testDriver = net_landriverlevel;

	for (n = 0; n < maxusers; n++)
	{
		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREQ_PLAYER_INFO);
		MSG_WriteByte (&net_message, n);
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (testSocket, net_message.data, net_message.cursize, &sendaddr);
	}
	SZ_Clear (&net_message);
	SchedulePollProcedure (&testPollProcedure, 0.1);
}

static qboolean		test2InProgress = false;
static int			test2Driver;
static sys_socket_t test2Socket;

static void			 Test2_Poll (void *);
static PollProcedure test2PollProcedure = {NULL, 0.0, Test2_Poll};

static void Test2_Poll (void *unused)
{
	struct qsockaddr clientaddr;
	int				 control;
	int				 len;
	char			 name[256];
	char			 value[256];

	net_landriverlevel = test2Driver;
	name[0] = 0;

	len = dfunc.Read (test2Socket, net_message.data, net_message.maxsize, &clientaddr);
	if (len < (int)sizeof (int))
		goto Reschedule;

	net_message.cursize = len;

	MSG_BeginReading ();
	control = BigLong (*((int *)net_message.data));
	MSG_ReadLong ();
	if (control == -1)
		goto Error;
	if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
		goto Error;
	if ((control & NETFLAG_LENGTH_MASK) != len)
		goto Error;

	if (MSG_ReadByte () != CCREP_RULE_INFO)
		goto Error;

	q_strlcpy (name, MSG_ReadString (), sizeof (name));
	if (name[0] == 0)
		goto Done;
	q_strlcpy (value, MSG_ReadString (), sizeof (value));

	Con_Printf ("%-16.16s  %-16.16s\n", name, value);

	SZ_Clear (&net_message);
	// save space for the header, filled in later
	MSG_WriteLong (&net_message, 0);
	MSG_WriteByte (&net_message, CCREQ_RULE_INFO);
	MSG_WriteString (&net_message, name);
	*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (test2Socket, net_message.data, net_message.cursize, &clientaddr);
	SZ_Clear (&net_message);

Reschedule:
	SchedulePollProcedure (&test2PollProcedure, 0.05);
	return;

Error:
	Con_Printf ("Unexpected repsonse to Rule Info request\n");
Done:
	dfunc.Close_Socket (test2Socket);
	test2InProgress = false;
	return;
}

static void Test2_f (void)
{
	const char		*host;
	size_t			 n;
	struct qsockaddr sendaddr;

	if (test2InProgress)
		return;

	host = Strip_Port (Cmd_Argv (1));

	if (host && hostCacheCount)
	{
		for (n = 0; n < hostCacheCount; n++)
		{
			if (q_strcasecmp (host, hostcache[n].name) == 0)
			{
				if (hostcache[n].driver != myDriverLevel)
					continue;
				net_landriverlevel = hostcache[n].ldriver;
				memcpy (&sendaddr, &hostcache[n].addr, sizeof (struct qsockaddr));
				break;
			}
		}

		if (n < hostCacheCount)
			goto JustDoIt;
	}

	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;

		// see if we can resolve the host name
		if (dfunc.GetAddrFromName (host, &sendaddr) != -1)
			break;
	}

	if (net_landriverlevel == net_numlandrivers)
	{
		Con_Printf ("Could not resolve %s\n", host);
		return;
	}

JustDoIt:
	test2Socket = dfunc.Open_Socket (0);
	if (test2Socket == INVALID_SOCKET)
		return;

	test2InProgress = true;
	test2Driver = net_landriverlevel;

	SZ_Clear (&net_message);
	// save space for the header, filled in later
	MSG_WriteLong (&net_message, 0);
	MSG_WriteByte (&net_message, CCREQ_RULE_INFO);
	MSG_WriteString (&net_message, "");
	*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (test2Socket, net_message.data, net_message.cursize, &sendaddr);
	SZ_Clear (&net_message);
	SchedulePollProcedure (&test2PollProcedure, 0.05);
}

int Datagram_Init (void)
{
	int			 i, num_inited;
	sys_socket_t csock;

#ifdef BAN_TEST
	banAddr.s_addr = INADDR_ANY;
	banMask.s_addr = INADDR_NONE;
#endif
	myDriverLevel = net_driverlevel;

	Cmd_AddCommand ("net_stats", NET_Stats_f);
	Cvar_RegisterVariable (&net_resend_adaptive);
	Cvar_RegisterVariable (&net_fakelag);
	Cvar_RegisterVariable (&net_fakejitter);
	Cvar_RegisterVariable (&net_fakeloss);
	Cvar_RegisterVariable (&net_fakeburst);
	Cvar_RegisterVariable (&net_fakestep);
	Cvar_RegisterVariable (&net_fakeseed);

	if (safemode || COM_CheckParm ("-nolan"))
		return -1;

	num_inited = 0;
	for (i = 0; i < net_numlandrivers; i++)
	{
		csock = net_landrivers[i].Init ();
		if (csock == INVALID_SOCKET)
			continue;
		net_landrivers[i].initialized = true;
		net_landrivers[i].controlSock = csock;
		net_landrivers[i].listeningSock = INVALID_SOCKET;
		num_inited++;
	}

	if (num_inited == 0)
		return -1;

#ifdef BAN_TEST
	Cmd_AddCommand ("ban", NET_Ban_f);
#endif
	Cmd_AddCommand ("test", Test_f);
	Cmd_AddCommand ("test2", Test2_f);

	return 0;
}

void Datagram_Shutdown (void)
{
	int i;

	Datagram_ClearQueuedPackets ();
	NET_DatagramConnectCancel ();
	Datagram_Listen (false);

	//
	// shutdown the lan drivers
	//
	for (i = 0; i < net_numlandrivers; i++)
	{
		if (net_landrivers[i].initialized)
		{
			net_landrivers[i].Shutdown ();
			net_landrivers[i].initialized = false;
		}
	}
}

void Datagram_Close (qsocket_t *sock)
{
	Datagram_DropQueuedPackets (sock);
	if (fakelag_owner == sock)
		Datagram_FakeLagReset (NULL);
	if (sock->isvirtual)
	{
		sock->isvirtual = false;
		sock->socket = INVALID_SOCKET;
	}
	else
		sfunc.Close_Socket (sock->socket);
}

void Datagram_Listen (qboolean state)
{
	qsocket_t *s;
	int		   i;
	qboolean   islistening = false;

	Datagram_ClearQueuedPackets ();
	ModTransfer_ServerForgetSockets ();
#ifdef USE_ICE
	/* Borrowed descriptors must be retired before Listen closes/rebinds them. */
	NQICE_UnshareGameSockets ();
#endif
	heartbeat_time = 0; // reset it

	for (i = 0; i < net_numlandrivers; i++)
	{
		if (net_landrivers[i].initialized)
		{
			net_landrivers[i].listeningSock = net_landrivers[i].Listen (state);
			if (net_landrivers[i].listeningSock != INVALID_SOCKET)
			{
				islistening = true;
#ifdef USE_ICE
				NQICE_ShareGameSocket (net_landrivers[i].listeningSock);
#endif
			}

			for (s = net_activeSockets; s; s = s->next)
			{
				if (s->isvirtual)
				{
					s->isvirtual = false;
					s->socket = INVALID_SOCKET;
				}
			}
		}
	}
	if (state && !islistening)
	{
		if (isDedicated)
			Sys_Error ("Unable to open any listening sockets\n");
		Con_Warning ("Unable to open any listening sockets\n");
	}
}

static struct qsockaddr rcon_response_address;
static sys_socket_t		rcon_response_socket;
static sys_socket_t		rcon_response_landriver;

static qboolean Datagram_ReadRconString (char *string)
{
	size_t length = 0;
	int	 c;

	for (;;)
	{
		c = MSG_ReadByte ();
		if (c < 0)
			return false;
		if (!c)
		{
			string[length] = 0;
			return true;
		}
		if (length >= MSG_READSTRING_SIZE - 1)
			return false;
		string[length++] = c;
	}
}

static qboolean Datagram_ParseInfoRequest (const byte *query, size_t query_length, qboolean *full, char *cookie, size_t cookie_size)
{
	size_t command_length, challenge_length, i;
	qboolean stripped_nul = false, stripped_line_ending = false;
	if (!cookie_size)
		return false;

	while (query_length)
	{
		if (!stripped_nul && query[query_length - 1] == 0)
		{
			query_length--;
			stripped_nul = true;
		}
		else if (!stripped_line_ending && query[query_length - 1] == '\n')
		{
			query_length--;
			if (query_length && query[query_length - 1] == '\r')
				query_length--;
			stripped_line_ending = true;
		}
		else
			break;
	}

	// Strip only final terminators, then validate every payload byte so embedded ones cannot hide a tail.
	if (query_length > sizeof ("getstatus") - 1 + 1 + cookie_size - 1)
		return false;
	for (i = 0; i < query_length; i++)
		if (query[i] < 0x20 || query[i] > 0x7e || query[i] == '\\')
			return false;

	if (query_length >= sizeof ("getinfo") - 1 && !memcmp (query, "getinfo", sizeof ("getinfo") - 1))
	{
		*full = false;
		command_length = sizeof ("getinfo") - 1;
	}
	else if (query_length >= sizeof ("getstatus") - 1 && !memcmp (query, "getstatus", sizeof ("getstatus") - 1))
	{
		*full = true;
		command_length = sizeof ("getstatus") - 1;
	}
	else
		return false;

	cookie[0] = 0;
	if (query_length == command_length)
		return true;
	if (query[command_length] != ' ')
		return false;

	challenge_length = query_length - command_length - 1;
	if (!challenge_length || challenge_length >= cookie_size)
		return false;
	for (i = command_length + 1; i < query_length; i++)
		if (query[i] <= ' ')
			return false;

	memcpy (cookie, query + command_length + 1, challenge_length);
	cookie[challenge_length] = 0;
	return true;
}

void					Datagram_Rcon_Flush (const char *text)
{
	sizebuf_t msg;
	byte	  buffer[8192];
	msg.data = buffer;
	msg.maxsize = sizeof (buffer);
	msg.allowoverflow = true;
	SZ_Clear (&msg);
	// save space for the header, filled in later
	MSG_WriteLong (&msg, 0);
	MSG_WriteByte (&msg, CCREP_RCON);
	MSG_WriteString (&msg, text);
	if (msg.overflowed)
		return;
	*((int *)msg.data) = BigLong (NETFLAG_CTL | (msg.cursize & NETFLAG_LENGTH_MASK));
	net_landrivers[rcon_response_landriver].Write (rcon_response_socket, msg.data, msg.cursize, &rcon_response_address);
}

/* Shared by ordinary discovery and the optional ICE broker. Keep the native
 * fields and protocol advertisement under the Datagram owner's policy. */
void Datagram_GenerateGetInfoString (char *out, size_t outsize)
{
	const char *gamedir = COM_GetGameNames (false);
	unsigned int numclients = 0, numbots = 0;
	char key[128], value[1024], previous[128] = "", existing[1024];
	cvar_t *var = NULL;
	if (!outsize)
		return;
	*out = 0;
	for (int i = 0; i < svs.maxclients; ++i)
		if (svs.clients[i].active)
		{
			++numclients;
			if (!svs.clients[i].netconnection)
				++numbots;
		}
	COM_Parse (com_protocolname.string);
	Info_SetKey (out, outsize, "gamename", com_token);
	Info_SetKey (out, outsize, "protocol", "3");
	Info_SetKey (out, outsize, "ver", ENGINE_NAME_AND_VER);
	Info_SetKey (out, outsize, "nqprotocol", va ("%u", sv.protocol));
	Info_SetKey (out, outsize, "modname", gamedir);
	Info_SetKey (out, outsize, "mapname", sv.name);
	Info_SetKey (out, outsize, "deathmatch", deathmatch.string);
	Info_SetKey (out, outsize, "teamplay", teamplay.string);
	Info_SetKey (out, outsize, "hostname", hostname.string);
	Info_SetKey (out, outsize, "clients", va ("%u", numclients));
	if (numbots)
		Info_SetKey (out, outsize, "bots", va ("%u", numbots));
	Info_SetKey (out, outsize, "sv_maxclients", va ("%i", svs.maxclients));
#ifdef USE_ICE
	if (NQICE_IsListening ())
	{
		Info_SetKey (out, outsize, "*wsaddr", NQICE_GetWsAddr ());
		Info_SetKey (out, outsize, "*fp", NQICE_GetFingerprint ());
	}
#endif
	/* Mod/QC metadata supplements native fields, never replaces them. */
	while (Info_FindNextKey (svs.serverinfo, previous, key, sizeof (key), value, sizeof (value)))
	{
		q_strlcpy (previous, key, sizeof (previous));
		if (!*Info_GetKey (out, key, existing, sizeof (existing)))
			Info_SetKey (out, outsize, key, value);
	}
	while ((var = Cvar_FindVarAfter (var ? var->name : "", CVAR_SERVERINFO)))
		if (!*Info_GetKey (out, var->name, existing, sizeof (existing)))
			Info_SetKey (out, outsize, var->name, var->string);
}

/* QSS-M broker listings enter the existing browser cache, without changing
 * Datagram's public-UDP discovery or supporting additional wire protocols. */
void Datagram_AddHostCacheInfo (struct qsockaddr *readaddr, const char *cname, const char *info)
{
	char protocol[64], users[32], maximum[32], *end;
	long version, count, capacity;
	size_t n;
	hostcache_t entry = {0};
	if (!info || (!readaddr && !cname))
		return;
	if (!cname)
		cname = dfunc.AddrToString (readaddr, false);
	if (!*cname || strlen (cname) >= sizeof (entry.cname))
		return;
	for (n = 0; n < hostCacheCount; ++n)
		if (!q_strcasecmp (hostcache[n].cname, cname))
			return;
	if (hostCacheCount >= HOSTCACHESIZE)
		return;
	Info_GetKey (info, "protocol", protocol, sizeof (protocol));
	version = strtol (protocol, &end, 10);
	// Accept the native legacy "3" and broker "3n" NetQuake summaries only.
	if (version != NET_PROTOCOL_VERSION || (*end && strcmp (end, "n")))
		return;
	Info_GetKey (info, "clients", users, sizeof (users));
	count = strtol (users, &end, 10);
	if (!*users || *end || count < 0 || count > MAX_SCOREBOARD)
		return;
	Info_GetKey (info, "sv_maxclients", maximum, sizeof (maximum));
	capacity = strtol (maximum, &end, 10);
	if (!*maximum || *end || capacity <= 0 || capacity > MAX_SCOREBOARD || count > capacity)
		return;
	Info_GetKey (info, "hostname", entry.name, sizeof (entry.name));
	Info_GetKey (info, "mapname", entry.map, sizeof (entry.map));
	Info_GetKey (info, "modname", entry.gamedir, sizeof (entry.gamedir));
	if (!*entry.map)
		return;
	if (!*entry.name)
		q_strlcpy (entry.name, "UNNAMED", sizeof (entry.name));
	q_strlcpy (entry.cname, cname, sizeof (entry.cname));
	entry.users = (int)count;
	entry.maxusers = (int)capacity;
	entry.driver = net_driverlevel;
	entry.ldriver = readaddr ? net_landriverlevel : -1;
	if (readaddr)
		entry.addr = *readaddr;
	hostcache[hostCacheCount++] = entry;
}

static void _Datagram_ServerControlPacket (sys_socket_t acceptsock, struct qsockaddr *clientaddr, byte *data, unsigned int length)
{
	struct qsockaddr newaddr;
	qsocket_t		*sock;
	qsocket_t		*s;
	int				 command;
	int				 control;
	int				 ret;
	int				 plnum;
	int				 mod; //, mod_ver, mod_flags, mod_passwd;	//proquake extensions

	if (length < sizeof (int) || length > NET_DATAGRAMSIZE)
		return;

	control = BigLong (*((int *)data));
	if (control == -1)
	{
#ifdef USE_ICE
		if (Datagram_ICEBrokerControl (data, length, clientaddr))
			return;
#endif
		qboolean full;
		char	 cookie[128];

		if (ModTransfer_ServerPacket ((ptrdiff_t)acceptsock, clientaddr, data, length))
			return;
		if (!sv_public.value)
			return;
		if (!Datagram_ParseInfoRequest (data + sizeof (int), length - sizeof (int), &full, cookie, sizeof (cookie)))
			return;
		{
			// master, as well as other clients, may send us one of these two packets to get our serverinfo data
			// masters only really need gamename and player counts. actual clients might want player names too.
			char info[2048];
			int i;
			size_t j;

			SZ_Clear (&net_message);
			MSG_WriteLong (&net_message, -1);
			MSG_WriteString (&net_message, full ? "statusResponse\n" : "infoResponse\n");
			net_message.cursize--;
			Datagram_GenerateGetInfoString (info, sizeof (info));
			MSG_WriteString (&net_message, info);
			net_message.cursize--;
			if (*cookie)
			{
				MSG_WriteString (&net_message, va ("\\challenge\\%s", cookie));
				net_message.cursize--;
			}

			if (full)
			{
				for (i = 0; i < svs.maxclients; i++)
				{
					if (svs.clients[i].active)
					{
						float total = 0;
						for (j = 0; j < NUM_PING_TIMES; j++)
							total += svs.clients[i].ping_times[j];
						total /= NUM_PING_TIMES;
						total *= 1000; // put it in ms

						MSG_WriteString (
							&net_message, va ("\n%i %i %i_%i \"%s\"", svs.clients[i].old_frags, (int)total, svs.clients[i].colors & 15,
											  svs.clients[i].colors >> 4, svs.clients[i].name));
						net_message.cursize--;
					}
				}
			}

			dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
			SZ_Clear (&net_message);
		}
		return;
	}
	if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
		return;
	if ((control & NETFLAG_LENGTH_MASK) != length)
		return;
	if (length > (unsigned int)net_message.maxsize)
		return;

	// sigh... FIXME: potentially abusive memcpy
	SZ_Clear (&net_message);
	SZ_Write (&net_message, data, length);

	MSG_BeginReading ();
	MSG_ReadLong ();

	command = MSG_ReadByte ();
	if (command == CCREQ_SERVER_INFO)
	{
		if (strcmp (MSG_ReadString (), "QUAKE") != 0)
			return;

		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREP_SERVER_INFO);
		dfunc.GetSocketAddr (acceptsock, &newaddr);
		MSG_WriteString (&net_message, dfunc.AddrToString (&newaddr, false));
		MSG_WriteString (&net_message, hostname.string);
		MSG_WriteString (&net_message, sv.name);
		MSG_WriteByte (&net_message, net_activeconnections);
		MSG_WriteByte (&net_message, svs.maxclients);
		MSG_WriteByte (&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear (&net_message);
		return;
	}

	if (command == CCREQ_PLAYER_INFO)
	{
		int		  playerNumber;
		int		  activeNumber;
		int		  clientNumber;
		client_t *client;

		playerNumber = MSG_ReadByte ();
		activeNumber = -1;

		for (clientNumber = 0, client = svs.clients; clientNumber < svs.maxclients; clientNumber++, client++)
		{
			if (client->active)
			{
				activeNumber++;
				if (activeNumber == playerNumber)
					break;
			}
		}

		if (clientNumber == svs.maxclients)
			return;

		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREP_PLAYER_INFO);
		MSG_WriteByte (&net_message, playerNumber);
		MSG_WriteString (&net_message, client->name);
		MSG_WriteLong (&net_message, client->colors);
		MSG_WriteLong (&net_message, (int)client->edict->v.frags);
		if (!client->netconnection)
		{
			MSG_WriteLong (&net_message, 0);
			MSG_WriteString (&net_message, "Bot");
		}
		else
		{
			MSG_WriteLong (&net_message, (int)(net_time - client->netconnection->connecttime));
			MSG_WriteString (&net_message, NET_QSocketGetMaskedAddressString (client->netconnection));
		}
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear (&net_message);

		return;
	}

	if (command == CCREQ_RULE_INFO)
	{
		const char *prevCvarName;
		cvar_t	   *var;

		// find the search start location
		prevCvarName = MSG_ReadString ();
		var = Cvar_FindVarAfter (prevCvarName, CVAR_SERVERINFO);

		// send the response
		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREP_RULE_INFO);
		if (var)
		{
			MSG_WriteString (&net_message, var->name);
			MSG_WriteString (&net_message, var->string);
		}
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear (&net_message);

		return;
	}

	if (command == CCREQ_RCON)
	{
		char		 password[MSG_READSTRING_SIZE]; // FIXME: this really needs crypto
		char		 command_string[MSG_READSTRING_SIZE];
		const char *response;

		if (!Datagram_ReadRconString (password) || !Datagram_ReadRconString (command_string))
			return;

		rcon_response_address = *clientaddr;
		rcon_response_socket = acceptsock;
		rcon_response_landriver = net_landriverlevel;

		if (!*rcon_password.string)
			response = "rcon is not enabled on this server";
		else if (!strcmp (password, rcon_password.string))
		{
			qcvm_t *oldvm = qcvm;
			int olddriver = net_driverlevel, oldlandriver = net_landriverlevel;

			Con_Redirect (Datagram_Rcon_Flush);
			PR_SwitchQCVM (NULL);
			Cmd_ExecuteString (command_string, src_command);
			Con_Redirect (NULL);
			net_driverlevel = olddriver;
			net_landriverlevel = oldlandriver;
			if (!sv.active)
				Host_EndGame ("Server shut down from rcon.");
			PR_SwitchQCVM (oldvm);
			return;
		}
		else if (!strcmp (password, "password"))
			response = "What, you really thought that would work? Seriously?";
		else if (!strcmp (password, "thebackdoor"))
			response = "Oh look! You found the backdoor. Don't let it slam you in the face on your way out.";
		else
			response = "Your password is just WRONG dude.";

		Datagram_Rcon_Flush (response);
		return;
	}

	if (command != CCREQ_CONNECT)
		return;

	if (strcmp (MSG_ReadString (), "QUAKE") != 0)
		return;

	if (MSG_ReadByte () != NET_PROTOCOL_VERSION)
	{
		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREP_REJECT);
		MSG_WriteString (&net_message, "Incompatible version.\n");
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear (&net_message);
		return;
	}

	// read proquake extensions
	mod = MSG_ReadByte ();
	if (msg_badread)
		mod = 0;
#if 0
	mod_ver = MSG_ReadByte();
	if (msg_badread) mod_ver = 0;
	mod_flags = MSG_ReadByte();
	if (msg_badread) mod_flags = 0;
	mod_passwd = MSG_ReadLong();
	if (msg_badread) mod_passwd = 0;
	(void)mod_ver;
	(void)mod_flags;
	(void)mod_passwd;
#endif

#ifdef BAN_TEST
	// check for a ban
	// fixme: no ipv6
	// fixme: only a single address? someone seriously underestimates tor.
	if (clientaddr->qsa_family == AF_INET)
	{
		in_addr_t testAddr;
		testAddr = ((struct sockaddr_in *)clientaddr)->sin_addr.s_addr;
		if ((testAddr & banMask.s_addr) == banAddr.s_addr)
		{
			SZ_Clear (&net_message);
			// save space for the header, filled in later
			MSG_WriteLong (&net_message, 0);
			MSG_WriteByte (&net_message, CCREP_REJECT);
			MSG_WriteString (&net_message, "You have been banned.\n");
			*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
			dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
			SZ_Clear (&net_message);
			return;
		}
	}
#endif

	// see if this guy is already connected
	for (s = net_activeSockets; s; s = s->next)
	{
		if (s->driver != net_driverlevel)
			continue;
		if (s->disconnected)
			continue;
		ret = dfunc.AddrCompare (clientaddr, &s->addr);
		if (ret == 0)
		{
			int i;

			// is this a duplicate connection reqeust?
			if (ret == 0 && net_time - s->connecttime < 2.0)
			{
				// yes, so send a duplicate reply
				SZ_Clear (&net_message);
				// save space for the header, filled in later
				MSG_WriteLong (&net_message, 0);
				MSG_WriteByte (&net_message, CCREP_ACCEPT);
				dfunc.GetSocketAddr (s->socket, &newaddr);
				MSG_WriteLong (&net_message, dfunc.GetSocketPort (&newaddr));
				if (s->proquake_angle_hack)
				{
					MSG_WriteByte (&net_message, 1);  // proquake
					MSG_WriteByte (&net_message, 30); // ver 30 should be safe. 34 screws with our single-server-socket stuff.
					MSG_WriteByte (&net_message, 0);  // no flags
				}
				*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
				dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
				SZ_Clear (&net_message);
				return;
			}
			// it's somebody coming back in from a crash/disconnect
			// so close the old qsocket and let their retry get them back in
			//			NET_Close(s);
			//			return;

			// FIXME: ideally we would just switch the connection over and restart it with a serverinfo packet.
			// warning: there might be packets in-flight which might mess up unreliable sequences.
			// so we attempt to ignore the request, and let the user restart.
			// FIXME: if this is an issue, it should be possible to reuse the previous connection's outgoing unreliable sequence. reliables should be less of an
			// issue as stray ones will be ignored anyway.
			// FIXME: needs challenges, so that other clients can't determine ip's and spoof a reconnect.
			for (i = 0; i < svs.maxclients; i++)
			{
				if (svs.clients[i].netconnection == s)
				{
					NET_Close (s); // close early, to avoid svc_disconnects confusing things.
					host_client = &svs.clients[i];
					SV_DropClient (false);
					break;
				}
			}
			return;
		}
	}

	// find a free player slot
	for (plnum = 0; plnum < svs.maxclients; plnum++)
		if (!svs.clients[plnum].active)
			break;
	if (plnum < svs.maxclients)
		sock = NET_NewQSocket ();
	else
		sock = NULL; // can happen due to botclients.

	if (sock == NULL) // no room; try to let him know
	{
		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREP_REJECT);
		MSG_WriteString (&net_message, "Server is full.\n");
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
		SZ_Clear (&net_message);
		return;
	}

	sock->proquake_angle_hack = (mod == 1);

	// everything is allocated, just fill in the details
	sock->isvirtual = true;
	sock->socket = acceptsock;
	sock->landriver = net_landriverlevel;
	sock->addr = *clientaddr;
	strcpy (sock->trueaddress, dfunc.AddrToString (clientaddr, false));
	strcpy (sock->maskedaddress, dfunc.AddrToString (clientaddr, true));

	// send him back the info about the server connection he has been allocated
	SZ_Clear (&net_message);
	// save space for the header, filled in later
	MSG_WriteLong (&net_message, 0);
	MSG_WriteByte (&net_message, CCREP_ACCEPT);
	dfunc.GetSocketAddr (sock->socket, &newaddr);
	MSG_WriteLong (&net_message, dfunc.GetSocketPort (&newaddr));
	//	MSG_WriteString(&net_message, dfunc.AddrToString(&newaddr));
	if (sock->proquake_angle_hack)
	{
		MSG_WriteByte (&net_message, 1);  // proquake
		MSG_WriteByte (&net_message, 30); // ver 30 should be safe. 34 screws with our single-server-socket stuff.
		MSG_WriteByte (&net_message, 0);
	}
	*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (acceptsock, net_message.data, net_message.cursize, clientaddr);
	SZ_Clear (&net_message);

	// spawn the client.
	// FIXME: come up with some challenge mechanism so that we don't go to the expense of spamming serverinfos+modellists+etc until we know that its an actual
	// connection attempt.
	svs.clients[plnum].netconnection = sock;
	SV_ConnectClient (plnum);
}

qsocket_t *Datagram_CheckNewConnections (void)
{
	// only needs to do master stuff now
	if (sv_public.value > 0)
	{
		if (Sys_DoubleTime () > heartbeat_time)
		{
			// darkplaces here refers to the master server protocol, rather than the game protocol
			//(specifies that the server responds to infoRequest packets from the master)
			char			 str[] = "\377\377\377\377heartbeat DarkPlaces\n";
			size_t			 k;
			struct qsockaddr addr;
			heartbeat_time = Sys_DoubleTime () + q_max (30, sv_heartbeat_interval.value);

			for (k = 0; net_masters[k].string; k++)
			{
				if (!*net_masters[k].string)
					continue;
				for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
				{
					if (net_landrivers[net_landriverlevel].initialized && dfunc.listeningSock != INVALID_SOCKET)
					{
						if (dfunc.GetAddrFromName (net_masters[k].string, &addr) >= 0)
						{
							if (sv_reportheartbeats.value)
								Con_Printf ("Sending heartbeat to %s\n", net_masters[k].string);
							dfunc.Write (dfunc.listeningSock, (byte *)str, strlen (str), &addr);
						}
						else
						{
							if (sv_reportheartbeats.value)
								Con_Printf ("Unable to resolve %s\n", net_masters[k].string);
						}
					}
				}
			}
		}
	}

	return NULL;
}

static void _Datagram_SendServerQuery (struct qsockaddr *addr, qboolean master)
{
	SZ_Clear (&net_message);
	if (master) // assume false if you want only the protocol 15 servers.
	{
		MSG_WriteLong (&net_message, ~0);
		MSG_WriteString (&net_message, "getinfo");
	}
	else
	{
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREQ_SERVER_INFO);
		MSG_WriteString (&net_message, "QUAKE");
		MSG_WriteByte (&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	}
	dfunc.Write (dfunc.controlSock, net_message.data, net_message.cursize, addr);
	SZ_Clear (&net_message);
}
static struct
{
	int				 driver;
	qboolean		 requery;
	qboolean		 master;
	struct qsockaddr addr;
}		   *hostlist;
size_t		hostlist_count;
size_t		hostlist_max;
static void _Datagram_AddPossibleHost (struct qsockaddr *addr, qboolean master)
{
	size_t u;
	for (u = 0; u < hostlist_count; u++)
	{
		if (!memcmp (&hostlist[u].addr, addr, sizeof (struct qsockaddr)) && hostlist[u].driver == net_landriverlevel)
		{ // we already know about it. it must have come from some other master. don't respam.
			return;
		}
	}
	if (hostlist_count == hostlist_max)
	{
		hostlist_max = hostlist_count + 16;
		hostlist = Mem_Realloc (hostlist, sizeof (*hostlist) * hostlist_max);
	}
	hostlist[hostlist_count].addr = *addr;
	hostlist[hostlist_count].requery = true;
	hostlist[hostlist_count].master = master;
	hostlist[hostlist_count].driver = net_landriverlevel;
	hostlist_count++;
}

static void Info_ReadKey (const char *info, const char *key, char *out, size_t outsize)
{
	size_t keylen = strlen (key);
	while (*info)
	{
		if (*info++ != '\\')
			break; // error / end-of-string

		if (!strncmp (info, key, keylen) && info[keylen] == '\\')
		{
			char *o = out, *e = out + outsize - 1;

			// skip the key name
			info += keylen + 1;
			// this is the old value for the key. copy it to the result
			while (*info && *info != '\\' && o < e)
				*o++ = *info++;
			*o++ = 0;

			// success!
			return;
		}
		else
		{
			// skip the key
			while (*info && *info != '\\')
				info++;

			// validate that its a value now
			if (*info++ != '\\')
				break; // error
			// skip the value
			while (*info && *info != '\\')
				info++;
		}
	}
	*out = 0;
}

static qboolean _Datagram_SearchForHosts (qboolean xmit)
{
	int				 ret;
	size_t			 n;
	size_t			 i;
	struct qsockaddr readaddr;
	struct qsockaddr myaddr;
	int				 control;
	qboolean		 sentsomething = false;

	dfunc.GetSocketAddr (dfunc.controlSock, &myaddr);
	if (xmit)
	{
		for (i = 0; i < hostlist_count; i++)
			hostlist[i].requery = true;

		SZ_Clear (&net_message);
		// save space for the header, filled in later
		MSG_WriteLong (&net_message, 0);
		MSG_WriteByte (&net_message, CCREQ_SERVER_INFO);
		MSG_WriteString (&net_message, "QUAKE");
		MSG_WriteByte (&net_message, NET_PROTOCOL_VERSION);
		*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
		dfunc.Broadcast (dfunc.controlSock, net_message.data, net_message.cursize);
		SZ_Clear (&net_message);

		if (slist_scope == SLIST_INTERNET)
		{
			struct qsockaddr masteraddr;
			char			*str;
			size_t			 m;
			for (m = 0; net_masters[m].string; m++)
			{
				if (!*net_masters[m].string)
					continue;
				if (dfunc.GetAddrFromName (net_masters[m].string, &masteraddr) >= 0)
				{
					const char *prot = com_protocolname.string;
					while (*prot)
					{ // send a request for each protocol
						prot = COM_Parse (prot);
						if (!prot)
							break;
						if (*com_token)
						{
							if (masteraddr.qsa_family == AF_INET6)
								str = va ("%c%c%c%cgetserversExt %s %u empty full ipv6" /*\x0A\n"*/, 255, 255, 255, 255, com_token, NET_PROTOCOL_VERSION);
							else
								str = va ("%c%c%c%cgetservers %s %u empty full" /*\x0A\n"*/, 255, 255, 255, 255, com_token, NET_PROTOCOL_VERSION);
							dfunc.Write (dfunc.controlSock, (byte *)str, strlen (str), &masteraddr);
						}
					}
				}
			}
		}
		sentsomething = true;
	}

	while ((ret = dfunc.Read (dfunc.controlSock, net_message.data, net_message.maxsize, &readaddr)) > 0)
	{
		if (ret < (int)sizeof (int))
			continue;
		net_message.cursize = ret;

		// don't answer our own query
		// Note: this doesn't really work too well if we're multi-homed.
		// we should probably just refuse to respond to serverinfo requests while we're scanning (chances are our server is going to die anyway).
		if (dfunc.AddrCompare (&readaddr, &myaddr) >= 0)
			continue;

		// is the cache full?
		if (hostCacheCount == HOSTCACHESIZE)
			continue;

		MSG_BeginReading ();
		control = BigLong (*((int *)net_message.data));
		MSG_ReadLong ();
		if (control == -1)
		{
			if (msg_readcount + 19 <= net_message.cursize && !strncmp ((char *)net_message.data + msg_readcount, "getserversResponse", 18))
			{
				struct qsockaddr addr;
				int				 j;
				msg_readcount += 18;
				for (;;)
				{
					switch (MSG_ReadByte ())
					{
					case '\\':
						memset (&addr, 0, sizeof (addr));
						addr.qsa_family = AF_INET;
						for (j = 0; j < 4; j++)
							((byte *)&((struct sockaddr_in *)&addr)->sin_addr)[j] = MSG_ReadByte ();
						((byte *)&((struct sockaddr_in *)&addr)->sin_port)[0] = MSG_ReadByte ();
						((byte *)&((struct sockaddr_in *)&addr)->sin_port)[1] = MSG_ReadByte ();
						if (!((struct sockaddr_in *)&addr)->sin_port)
							msg_badread = true;
						break;
					case '/':
						memset (&addr, 0, sizeof (addr));
						addr.qsa_family = AF_INET6;
						for (j = 0; j < 16; j++)
							((byte *)&((struct sockaddr_in6 *)&addr)->sin6_addr)[j] = MSG_ReadByte ();
						((byte *)&((struct sockaddr_in6 *)&addr)->sin6_port)[0] = MSG_ReadByte ();
						((byte *)&((struct sockaddr_in6 *)&addr)->sin6_port)[1] = MSG_ReadByte ();
						if (!((struct sockaddr_in6 *)&addr)->sin6_port)
							msg_badread = true;
						break;
					default:
						memset (&addr, 0, sizeof (addr));
						msg_badread = true;
						break;
					}
					if (msg_badread)
						break;
					_Datagram_AddPossibleHost (&addr, true);
					sentsomething = true;
				}
			}
			else if (msg_readcount + 13 <= net_message.cursize && !strncmp ((char *)net_message.data + msg_readcount, "infoResponse\n", 13))
			{ // response from a dpp7 server (or possibly 15, no idea really)
				char		tmp[1024];
				const char *info = MSG_ReadString () + 13;

				// search the cache for this server
				for (n = 0; n < hostCacheCount; n++)
				{
					if (dfunc.AddrCompare (&readaddr, &hostcache[n].addr) == 0)
						break;
				}

				// is it already there?
				if (n < hostCacheCount)
				{
					if (*hostcache[n].cname)
						continue;
				}
				else
				{
					// add it
					hostCacheCount++;
				}
				Info_ReadKey (info, "hostname", hostcache[n].name, sizeof (hostcache[n].name));
				if (!*hostcache[n].name)
					q_strlcpy (hostcache[n].name, "UNNAMED", sizeof (hostcache[n].name));
				Info_ReadKey (info, "mapname", hostcache[n].map, sizeof (hostcache[n].map));
				Info_ReadKey (info, "modname", hostcache[n].gamedir, sizeof (hostcache[n].gamedir));

				Info_ReadKey (info, "clients", tmp, sizeof (tmp));
				hostcache[n].users = atoi (tmp);
				Info_ReadKey (info, "sv_maxclients", tmp, sizeof (tmp));
				hostcache[n].maxusers = atoi (tmp);
				Info_ReadKey (info, "protocol", tmp, sizeof (tmp));
				if (atoi (tmp) != NET_PROTOCOL_VERSION)
				{
					q_strlcpy (hostcache[n].cname, hostcache[n].name, sizeof (hostcache[n].cname));
					q_snprintf (hostcache[n].name, sizeof (hostcache[n].name), "*%s", hostcache[n].cname);
				}
				memcpy (&hostcache[n].addr, &readaddr, sizeof (struct qsockaddr));
				hostcache[n].driver = net_driverlevel;
				hostcache[n].ldriver = net_landriverlevel;
				q_strlcpy (hostcache[n].cname, dfunc.AddrToString (&readaddr, false), sizeof (hostcache[n].cname));

				// check for a name conflict
				for (i = 0; i < hostCacheCount; i++)
				{
					if (i == n)
						continue;
					if (q_strcasecmp (hostcache[n].cname, hostcache[i].cname) == 0)
					{ // this is a dupe.
						hostCacheCount--;
						break;
					}
					if (q_strcasecmp (hostcache[n].name, hostcache[i].name) == 0)
					{
						i = strlen (hostcache[n].name);
						if (i < 15 && hostcache[n].name[i - 1] > '8')
						{
							hostcache[n].name[i] = '0';
							hostcache[n].name[i + 1] = 0;
						}
						else
							hostcache[n].name[i - 1]++;

						i = (size_t)-1;
					}
				}
			}
			continue;
		}
		if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
			continue;
		if ((control & NETFLAG_LENGTH_MASK) != ret)
			continue;

		if (MSG_ReadByte () != CCREP_SERVER_INFO)
			continue;

		MSG_ReadString ();
		// dfunc.GetAddrFromName(MSG_ReadString(), &peeraddr);
		/*if (dfunc.AddrCompare(&readaddr, &peeraddr) != 0)
		{
			char read[NET_NAMELEN];
			char peer[NET_NAMELEN];
			q_strlcpy(read, dfunc.AddrToString(&readaddr), sizeof(read));
			q_strlcpy(peer, dfunc.AddrToString(&peeraddr), sizeof(peer));
			Con_SafePrintf("Server at %s claimed to be at %s\n", read, peer);
		}*/

		// search the cache for this server
		for (n = 0; n < hostCacheCount; n++)
		{
			if (dfunc.AddrCompare (&readaddr, &hostcache[n].addr) == 0)
				break;
		}

		// is it already there?
		if (n < hostCacheCount)
		{
			if (*hostcache[n].cname)
				continue;
		}
		else
		{
			// add it
			hostCacheCount++;
		}
		q_strlcpy (hostcache[n].name, MSG_ReadString (), sizeof (hostcache[n].name));
		if (!*hostcache[n].name)
			q_strlcpy (hostcache[n].name, "UNNAMED", sizeof (hostcache[n].name));
		q_strlcpy (hostcache[n].map, MSG_ReadString (), sizeof (hostcache[n].map));
		hostcache[n].users = MSG_ReadByte ();
		hostcache[n].maxusers = MSG_ReadByte ();
		if (MSG_ReadByte () != NET_PROTOCOL_VERSION)
		{
			q_strlcpy (hostcache[n].cname, hostcache[n].name, sizeof (hostcache[n].cname));
			hostcache[n].cname[14] = 0;
			q_snprintf (hostcache[n].name, sizeof (hostcache[n].name), "*%s", hostcache[n].cname);
		}
		memcpy (&hostcache[n].addr, &readaddr, sizeof (struct qsockaddr));
		hostcache[n].driver = net_driverlevel;
		hostcache[n].ldriver = net_landriverlevel;
		q_strlcpy (hostcache[n].cname, dfunc.AddrToString (&readaddr, false), sizeof (hostcache[n].cname));

		// check for a name conflict
		for (i = 0; i < hostCacheCount; i++)
		{
			if (i == n)
				continue;
			if (q_strcasecmp (hostcache[n].cname, hostcache[i].cname) == 0)
			{ // this is a dupe.
				hostCacheCount--;
				break;
			}
			if (q_strcasecmp (hostcache[n].name, hostcache[i].name) == 0)
			{
				i = strlen (hostcache[n].name);
				if (i < 15 && hostcache[n].name[i - 1] > '8')
				{
					hostcache[n].name[i] = '0';
					hostcache[n].name[i + 1] = 0;
				}
				else
					hostcache[n].name[i - 1]++;

				i = (size_t)-1;
			}
		}
	}

	if (!xmit)
	{
		n = 4; // should be time-based. meh.
		for (i = 0; i < hostlist_count; i++)
		{
			if (hostlist[i].requery && hostlist[i].driver == net_landriverlevel)
			{
				hostlist[i].requery = false;
				_Datagram_SendServerQuery (&hostlist[i].addr, hostlist[i].master);
				sentsomething = true;
				n--;
				if (!n)
					break;
			}
		}
	}
	return sentsomething;
}

qboolean Datagram_SearchForHosts (qboolean xmit)
{
	qboolean ret = false;
	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (hostCacheCount == HOSTCACHESIZE)
			break;
		if (net_landrivers[net_landriverlevel].initialized)
			ret |= _Datagram_SearchForHosts (xmit);
	}
	return ret;
}

typedef enum
{
	DATAGRAM_CONNECT_PHASE_IDLE = 0,
	DATAGRAM_CONNECT_PHASE_RESOLVE,
	DATAGRAM_CONNECT_PHASE_OPEN_SOCKET,
	DATAGRAM_CONNECT_PHASE_SEND_REQUEST,
	DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE
} datagram_connect_phase_t;

typedef struct
{
	qboolean active;
	qboolean synchronous;
	qboolean resolved_any;
	qboolean legacy_menu_on_failure;
	qboolean legacy_reason_on_failure;
	datagram_connect_phase_t phase;
	char *host;
	int landriver;
	struct qsockaddr serveraddr;
	sys_socket_t newsock;
	qsocket_t *sock;
	int attempt;
	double attempt_start_time;
	char reason[64];
} datagram_connect_ctx_t;

#define DATAGRAM_CONNECT_ATTEMPTS 3

static datagram_connect_ctx_t datagram_connect_ctx = {
	false, false, false, false, false, DATAGRAM_CONNECT_PHASE_IDLE, NULL, -1, {0}, INVALID_SOCKET, NULL, 0, 0.0, {0}
};

static void Datagram_ConnectAsyncSetReason (const char *reason)
{
	if (!reason || !*reason)
		reason = "connect failed";
	q_strlcpy (datagram_connect_ctx.reason, reason, sizeof (datagram_connect_ctx.reason));
}

static void Datagram_ConnectAsyncSetLegacyFailure (const char *reason)
{
	Datagram_ConnectAsyncSetReason (reason);
	datagram_connect_ctx.legacy_menu_on_failure = true;
	datagram_connect_ctx.legacy_reason_on_failure = true;
}

static void Datagram_ConnectAsyncReleaseSocket (void)
{
	if (datagram_connect_ctx.sock)
	{
		NET_FreeQSocket (datagram_connect_ctx.sock);
		datagram_connect_ctx.sock = NULL;
	}

	if (datagram_connect_ctx.newsock != INVALID_SOCKET)
	{
		if (datagram_connect_ctx.landriver >= 0 &&
			datagram_connect_ctx.landriver < net_numlandrivers &&
			net_landrivers[datagram_connect_ctx.landriver].Close_Socket)
		{
			net_landrivers[datagram_connect_ctx.landriver].Close_Socket (datagram_connect_ctx.newsock);
		}
		datagram_connect_ctx.newsock = INVALID_SOCKET;
	}
}

static void Datagram_ConnectAsyncFreeHost (void)
{
	if (datagram_connect_ctx.host)
	{
		Mem_Free (datagram_connect_ctx.host);
		datagram_connect_ctx.host = NULL;
	}
}

static net_connect_result_t Datagram_ConnectAsyncFinalizeFailure (const char **outreason)
{
	if (!*datagram_connect_ctx.reason)
		Datagram_ConnectAsyncSetReason ("connect failed");

	Datagram_ConnectAsyncReleaseSocket ();
	if (datagram_connect_ctx.legacy_reason_on_failure)
		q_strlcpy (m_return_reason, datagram_connect_ctx.reason, sizeof (m_return_reason));

	if (datagram_connect_ctx.legacy_menu_on_failure && m_return_onerror)
	{
		key_dest = key_menu;
		m_state = m_return_state;
		m_return_onerror = false;
	}

	datagram_connect_ctx.active = false;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
	datagram_connect_ctx.landriver = -1;
	Datagram_ConnectAsyncFreeHost ();
	if (outreason)
		*outreason = datagram_connect_ctx.reason;
	return NET_CONNECT_FAILED;
}

static void Datagram_ConnectAsyncStepToNextDriver (void)
{
	Datagram_ConnectAsyncReleaseSocket ();
	datagram_connect_ctx.landriver++;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE;
	datagram_connect_ctx.attempt = 0;
	datagram_connect_ctx.attempt_start_time = 0;
}

static void Datagram_ConnectAsyncSendRequest (void)
{
	net_landriverlevel = datagram_connect_ctx.landriver;

	if (datagram_connect_ctx.attempt == 0)
	{
		Con_SafePrintf ("trying...\n");
		if (datagram_connect_ctx.synchronous)
			SCR_UpdateScreen (false);
	}

	SZ_Clear (&net_message);
	MSG_WriteLong (&net_message, 0);
	MSG_WriteByte (&net_message, CCREQ_CONNECT);
	MSG_WriteString (&net_message, "QUAKE");
	MSG_WriteByte (&net_message, NET_PROTOCOL_VERSION);
	if (datagram_connect_ctx.sock->proquake_angle_hack)
	{
		Con_DWarning ("Attempting to use ProQuake angle hack\n");
		MSG_WriteByte (&net_message, 1);
		MSG_WriteByte (&net_message, 34);
		MSG_WriteByte (&net_message, 0);
		MSG_WriteLong (&net_message, 0);
	}
	*((int *)net_message.data) = BigLong (NETFLAG_CTL | (net_message.cursize & NETFLAG_LENGTH_MASK));
	dfunc.Write (datagram_connect_ctx.newsock, net_message.data, net_message.cursize, &datagram_connect_ctx.serveraddr);
	SZ_Clear (&net_message);

#define DPGETCHALLENGE "\xff\xff\xff\xffgetchallenge\n"
	dfunc.Write (datagram_connect_ctx.newsock, (byte *)DPGETCHALLENGE, strlen (DPGETCHALLENGE), &datagram_connect_ctx.serveraddr);
#undef DPGETCHALLENGE

	datagram_connect_ctx.attempt_start_time = SetNetTime ();
}

void NET_DatagramConnectCancel (void)
{
	Datagram_ConnectAsyncReleaseSocket ();
	Datagram_ConnectAsyncFreeHost ();
	datagram_connect_ctx.active = false;
	datagram_connect_ctx.synchronous = false;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
	datagram_connect_ctx.landriver = -1;
}

qboolean NET_DatagramConnectStart (const char *host)
{
	NET_DatagramConnectCancel ();

	if (!host || !*host)
		return false;

	host = Strip_Port (host);
	memset (&datagram_connect_ctx, 0, sizeof (datagram_connect_ctx));
	datagram_connect_ctx.host = q_strdup (host);
	datagram_connect_ctx.active = true;
	datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_RESOLVE;
	datagram_connect_ctx.landriver = 0;
	datagram_connect_ctx.newsock = INVALID_SOCKET;

	return true;
}

net_connect_result_t NET_DatagramConnectFrame (qsocket_t **outsock, const char **outreason)
{
	struct qsockaddr readaddr;
	int ret;
	int control;
	int port;

	if (outsock)
		*outsock = NULL;
	if (outreason)
		*outreason = NULL;

	if (!datagram_connect_ctx.active)
		return NET_CONNECT_FAILED;
	if (!outsock)
	{
		Datagram_ConnectAsyncSetReason ("connect failed");
		return Datagram_ConnectAsyncFinalizeFailure (outreason);
	}

	SetNetTime ();

	while (datagram_connect_ctx.active)
	{
		switch (datagram_connect_ctx.phase)
		{
		case DATAGRAM_CONNECT_PHASE_RESOLVE:
			for (; datagram_connect_ctx.landriver < net_numlandrivers; datagram_connect_ctx.landriver++)
			{
				if (!net_landrivers[datagram_connect_ctx.landriver].initialized)
					continue;

				net_landriverlevel = datagram_connect_ctx.landriver;
				if (dfunc.GetAddrFromName (datagram_connect_ctx.host, &datagram_connect_ctx.serveraddr) != -1)
				{
					datagram_connect_ctx.resolved_any = true;
					datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_OPEN_SOCKET;
					break;
				}
			}

			if (datagram_connect_ctx.phase != DATAGRAM_CONNECT_PHASE_OPEN_SOCKET)
			{
				if (!datagram_connect_ctx.resolved_any)
				{
					Datagram_ConnectAsyncSetReason ("Could not resolve");
					Con_SafePrintf ("Could not resolve %s\n", datagram_connect_ctx.host);
				}
				return Datagram_ConnectAsyncFinalizeFailure (outreason);
			}
			break;

		case DATAGRAM_CONNECT_PHASE_OPEN_SOCKET:
			net_landriverlevel = datagram_connect_ctx.landriver;
			datagram_connect_ctx.newsock = dfunc.Open_Socket (0);
			if (datagram_connect_ctx.newsock == INVALID_SOCKET)
			{
				Datagram_ConnectAsyncSetReason ("Open socket failed");
				Datagram_ConnectAsyncStepToNextDriver ();
				break;
			}

			net_driverlevel = myDriverLevel;
			datagram_connect_ctx.sock = NET_NewQSocket ();
			if (!datagram_connect_ctx.sock)
			{
				Datagram_ConnectAsyncSetReason ("No qsocket available");
				Datagram_ConnectAsyncStepToNextDriver ();
				break;
			}

			datagram_connect_ctx.sock->driver = myDriverLevel;
			datagram_connect_ctx.sock->socket = datagram_connect_ctx.newsock;
			datagram_connect_ctx.sock->landriver = datagram_connect_ctx.landriver;
			datagram_connect_ctx.sock->proquake_angle_hack = true;

			if (dfunc.Connect (datagram_connect_ctx.newsock, &datagram_connect_ctx.serveraddr) == -1)
			{
				Datagram_ConnectAsyncSetReason ("Connect request failed");
				datagram_connect_ctx.legacy_menu_on_failure = true;
				Datagram_ConnectAsyncStepToNextDriver ();
				break;
			}

			datagram_connect_ctx.attempt = 0;
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_SEND_REQUEST;
			break;

		case DATAGRAM_CONNECT_PHASE_SEND_REQUEST:
			Datagram_ConnectAsyncSendRequest ();
			datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE;
			return NET_CONNECT_PENDING;

		case DATAGRAM_CONNECT_PHASE_WAIT_RESPONSE:
			net_landriverlevel = datagram_connect_ctx.landriver;
			/* Check the deadline before reading: a stream of unrelated or
			 * malformed packets must not keep the synchronous caller spinning. */
			if ((SetNetTime () - datagram_connect_ctx.attempt_start_time) >= 2.5)
			{
				if (datagram_connect_ctx.attempt + 1 < DATAGRAM_CONNECT_ATTEMPTS)
				{
					datagram_connect_ctx.attempt++;
					Con_SafePrintf ("still trying...\n");
					if (datagram_connect_ctx.synchronous)
						SCR_UpdateScreen (false);
					datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_SEND_REQUEST;
					return NET_CONNECT_PENDING;
				}

				Datagram_ConnectAsyncSetLegacyFailure ("No Response");
				Con_Printf ("%s\n", datagram_connect_ctx.reason);
				Datagram_ConnectAsyncStepToNextDriver ();
				break;
			}
			ret = dfunc.Read (datagram_connect_ctx.newsock, net_message.data, net_message.maxsize, &readaddr);

			if (ret > 0)
			{
				if (dfunc.AddrCompare (&readaddr, &datagram_connect_ctx.serveraddr) != 0)
				{
					Con_SafePrintf ("wrong reply address\n");
					Con_SafePrintf ("Expected: %s | %s\n", dfunc.AddrToString (&datagram_connect_ctx.serveraddr, false), StrAddr (&datagram_connect_ctx.serveraddr));
					Con_SafePrintf ("Received: %s | %s\n", dfunc.AddrToString (&readaddr, false), StrAddr (&readaddr));
					if (datagram_connect_ctx.synchronous)
						SCR_UpdateScreen (false);
					return NET_CONNECT_PENDING;
				}

				if (ret < (int)sizeof (int))
					return NET_CONNECT_PENDING;

				net_message.cursize = ret;
				MSG_BeginReading ();
				control = BigLong (*((int *)net_message.data));
				MSG_ReadLong ();

				if (control == -1)
				{
					const char *s = MSG_ReadString ();
					if (!strncmp (s, "challenge ", 10))
					{
						char buf[1024];
						q_snprintf (buf, sizeof (buf), "%c%c%c%cconnect\\protocol\\darkplaces 3\\protocols\\RMQ FITZ QUAKE\\challenge\\%s",
							255, 255, 255, 255, s + 10);
						dfunc.Write (datagram_connect_ctx.newsock, (byte *)buf, strlen (buf), &datagram_connect_ctx.serveraddr);
						return NET_CONNECT_PENDING;
					}
					if (!strcmp (s, "accept"))
					{
						memcpy (&datagram_connect_ctx.sock->addr, &datagram_connect_ctx.serveraddr, sizeof (struct qsockaddr));
						datagram_connect_ctx.sock->proquake_angle_hack = false;
						port = 0;
						goto datagram_connect_accepted;
					}
					return NET_CONNECT_PENDING;
				}

				if ((control & (~NETFLAG_LENGTH_MASK)) != (int)NETFLAG_CTL)
					return NET_CONNECT_PENDING;
				if ((control & NETFLAG_LENGTH_MASK) != ret)
					return NET_CONNECT_PENDING;

				ret = MSG_ReadByte ();
				if (ret == CCREP_REJECT)
				{
					const char *reason = MSG_ReadString ();
					Datagram_ConnectAsyncSetLegacyFailure (reason);
					Con_Printf ("%s\n", datagram_connect_ctx.reason);
					Datagram_ConnectAsyncStepToNextDriver ();
					break;
				}

				if (ret != CCREP_ACCEPT)
				{
					Datagram_ConnectAsyncSetLegacyFailure ("Bad Response");
					Con_Printf ("%s\n", datagram_connect_ctx.reason);
					Datagram_ConnectAsyncStepToNextDriver ();
					break;
				}

				memcpy (&datagram_connect_ctx.sock->addr, &datagram_connect_ctx.serveraddr, sizeof (struct qsockaddr));
				port = MSG_ReadLong ();
				if (msg_badread)
				{
					Datagram_ConnectAsyncSetLegacyFailure ("Bad Response");
					Datagram_ConnectAsyncStepToNextDriver ();
					break;
				}
				if (datagram_connect_ctx.sock->proquake_angle_hack)
				{
					byte mod = (msg_readcount < net_message.cursize) ? MSG_ReadByte () : 0;
					byte ver = (msg_readcount < net_message.cursize) ? MSG_ReadByte () : 0;
					byte flags = (msg_readcount < net_message.cursize) ? MSG_ReadByte () : 0;
					(void)ver;

					if (mod == 1)
					{
						if (flags & 1)
						{
							Datagram_ConnectAsyncSetLegacyFailure ("Server is incompatible");
							Con_Printf ("%s\n", datagram_connect_ctx.reason);
							Datagram_ConnectAsyncStepToNextDriver ();
							break;
						}
						datagram_connect_ctx.sock->proquake_angle_hack = true;
					}
					else
						datagram_connect_ctx.sock->proquake_angle_hack = false;
				}

datagram_connect_accepted:
				if (port)
					dfunc.SetSocketPort (&datagram_connect_ctx.sock->addr, port);
				/* Reconnect to the numeric control endpoint. The accepted game
				 * socket may use another port, and trueaddress may be reverse DNS. */
				q_strlcpy (datagram_connect_ctx.sock->connectaddress,
					dfunc.AddrToString (&datagram_connect_ctx.serveraddr, false),
					sizeof (datagram_connect_ctx.sock->connectaddress));

				if (datagram_connect_ctx.synchronous)
				{
					dfunc.GetNameFromAddr (&datagram_connect_ctx.serveraddr, datagram_connect_ctx.sock->trueaddress);
					dfunc.GetNameFromAddr (&datagram_connect_ctx.serveraddr, datagram_connect_ctx.sock->maskedaddress);
				}
				else
				{
					/* Reverse DNS can stall a VR frame after the reply arrives. */
					q_strlcpy (datagram_connect_ctx.sock->trueaddress,
						dfunc.AddrToString (&datagram_connect_ctx.serveraddr, false),
						sizeof (datagram_connect_ctx.sock->trueaddress));
					q_strlcpy (datagram_connect_ctx.sock->maskedaddress,
						dfunc.AddrToString (&datagram_connect_ctx.serveraddr, true),
						sizeof (datagram_connect_ctx.sock->maskedaddress));
				}
				datagram_connect_ctx.sock->lastMessageTime = SetNetTime ();

				if (dfunc.Connect (datagram_connect_ctx.newsock, &datagram_connect_ctx.sock->addr) == -1)
				{
					Datagram_ConnectAsyncSetLegacyFailure ("Connect to Game failed");
					Con_Printf ("%s\n", datagram_connect_ctx.reason);
					Datagram_ConnectAsyncStepToNextDriver ();
					break;
				}

				Con_Printf ("Connection accepted\n");
				m_return_onerror = false;
				*outsock = datagram_connect_ctx.sock;
				datagram_connect_ctx.sock = NULL;
				datagram_connect_ctx.newsock = INVALID_SOCKET;
				datagram_connect_ctx.active = false;
				datagram_connect_ctx.phase = DATAGRAM_CONNECT_PHASE_IDLE;
				datagram_connect_ctx.landriver = -1;
				Datagram_ConnectAsyncFreeHost ();
				return NET_CONNECT_COMPLETE;
			}

			if (ret == -1)
			{
				Datagram_ConnectAsyncSetLegacyFailure ("Network Error");
				Con_Printf ("%s\n", datagram_connect_ctx.reason);
				Datagram_ConnectAsyncStepToNextDriver ();
				break;
			}

			return NET_CONNECT_PENDING;

		default:
			Datagram_ConnectAsyncSetReason ("connect failed");
			return Datagram_ConnectAsyncFinalizeFailure (outreason);
		}
	}

	return Datagram_ConnectAsyncFinalizeFailure (outreason);
}

qsocket_t *Datagram_Connect (const char *host)
{
	qsocket_t *ret = NULL;
	const char *reason = NULL;
	net_connect_result_t result;

	if (!NET_DatagramConnectStart (host))
		return NULL;

	datagram_connect_ctx.synchronous = true;
	do
	{
		result = NET_DatagramConnectFrame (&ret, &reason);
	} while (result == NET_CONNECT_PENDING);

	datagram_connect_ctx.synchronous = false;
	(void)reason;
	return result == NET_CONNECT_COMPLETE ? ret : NULL;
}

/*
Spike: added this to list more than one ipv4 address (many people are still multi-homed)
*/
int Datagram_QueryAddresses (qhostaddr_t *addresses, int maxaddresses)
{
	int result = 0;
	for (net_landriverlevel = 0; net_landriverlevel < net_numlandrivers; net_landriverlevel++)
	{
		if (!net_landrivers[net_landriverlevel].initialized)
			continue;
		if (result == maxaddresses)
			break;
		if (net_landrivers[net_landriverlevel].QueryAddresses)
			result += net_landrivers[net_landriverlevel].QueryAddresses (addresses + result, maxaddresses - result);
	}
	return result;
}
