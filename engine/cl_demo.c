// libcod1 engine: demos (CL_Record_f 0x40e540, CL_PlayDemo_f 0x40eb40, CL_ReadDemoMessage 0x40e9c0):
// recording the server's messages as received, playing them back, timedemo
#include <SDL3/SDL.h>
#include "cl_local.h"

demo_t demo;
static void demo_read(void);

// ---- demos (CL_Record_f 0x40e540, CL_PlayDemo_f 0x40eb40, CL_ReadDemoMessage 0x40e9c0). A demo is a
// stream of messages, each: long serverMessageSequence, long length, then the message as it came off
// the netchan (reliable field + static-Huffman block, unscrambled). The first message is a gamestate
// the client builds from its current state; the rest are recorded live. demos/<name>.dm_1.

void CL_DemoWrite(int seq, const uint8_t *data, int len)
{
	if (!demo.rec)
		return;
	SDL_WriteIO(demo.rec, &seq, 4);
	SDL_WriteIO(demo.rec, &len, 4);
	SDL_WriteIO(demo.rec, data, (size_t)len);
}

// the current gamestate as the first demo message (CL_Record_f): reliableSequence, then the block
static void write_demo_gamestate(void)
{
	static const entity_wire_t null;
	static uint8_t block[MAX_MSGLEN * 2], out[MAX_MSGLEN * 2];
	msg_t m;
	MSG_Init(&m, block, sizeof block);
	MSG_WriteByte(&m, svc_gamestate);
	MSG_WriteLong(&m, cl.server_command_sequence);
	for (int i = 0; i < MAX_CONFIGSTRINGS; i++)
		if (cl.configstrings[i] && cl.configstrings[i][0]) {
			MSG_WriteByte(&m, svc_configstring);
			MSG_WriteShort(&m, i);
			MSG_WriteBigString(&m, cl.configstrings[i]);
		}
	for (int i = 1; i < MAX_GENTITIES; i++) // baseline 0 isn't sent (the worldspawn)
		if (cl.baseline_present[i]) {
			MSG_WriteByte(&m, svc_baseline);
			MSG_WriteBits(&m, i, GENTITYNUM_BITS);
			MSG_WriteDeltaEntity(&m, &null, &cl.baselines[i], 1);
		}
	MSG_WriteByte(&m, svc_EOF);
	MSG_WriteLong(&m, cl.client_num);
	MSG_WriteLong(&m, cl.checksum_feed);
	MSG_WriteByte(&m, svc_EOF);
	memcpy(out, &cl.reliable_sequence, 4); // the message: reliable field + the Huffman block
	int n = 4 + Huff_EncodeBlock(block, m.cursize, out + 4, sizeof out - 4);
	CL_DemoWrite(cl.server_message_sequence, out, n);
}

void CL_DemoStopRecord(void)
{
	if (!demo.rec)
		return;
	int minus1 = -1; // the end marker: two longs of -1 (CL_StopRecord_f 0x40e430)
	SDL_WriteIO(demo.rec, &minus1, 4);
	SDL_WriteIO(demo.rec, &minus1, 4);
	SDL_CloseIO(demo.rec);
	demo.rec = NULL;
	demo.waiting = 0;
	Com_Printf("Stopped demo.\n");
}

static void demo_completed(void); // playback reached the end

// one demo message per call (CL_ReadDemoMessage): parse it as a server message, or finish
static void demo_read(void)
{
	int seq, len;
	if (!demo.playing)
		return;
	if (demo.pos + 8 > demo.size) {
		demo_completed();
		return;
	}
	memcpy(&seq, demo.data + demo.pos, 4);
	memcpy(&len, demo.data + demo.pos + 4, 4);
	demo.pos += 8;
	if (seq == -1 || len == -1) {
		demo_completed();
		return;
	}
	if (len < 0 || len > MAX_MSGLEN)
		Com_Error("CL_ReadDemoMessage: demoMsglen > MAX_MSGLEN");
	if (demo.pos + len > demo.size) {
		Com_Printf("Demo file was truncated.\n");
		demo_completed();
		return;
	}
	static uint8_t buf[MAX_MSGLEN];
	memcpy(buf, demo.data + demo.pos, (size_t)len);
	demo.pos += len;
	CL_ParseServerMessage(buf, len, (uint32_t)seq);
}

static void CL_Record_f(void)
{
	if (demo.rec) {
		Com_Printf("Already recording.\n");
		return;
	}
	if (cl.state < CA_PRIMED || !cl.snap) {
		Com_Printf("You must be in a level to record.\n");
		return;
	}
	char name[256], path[MAX_OSPATH];
	if (Cmd_Argc() > 1)
		SDL_strlcpy(name, Cmd_Argv(1), sizeof name);
	else // the first free demoNNNN (CL_DemoFilename 0x40e4b0)
		for (int i = 0;; i++) {
			snprintf(name, sizeof name, i > 9999 ? "demo9999" : "demo%04d", i);
			snprintf(path, sizeof path, "demos/%s.dm_1", name);
			if (i > 9999 || !FS_FileExists(path))
				break;
		}
	snprintf(path, sizeof path, "demos/%s.dm_1", name);
	demo.rec = FS_GameOpenMode(path, "wb");
	if (!demo.rec) {
		Com_Printf("couldn't open %s.\n", path);
		return;
	}
	Com_Printf("recording to %s.\n", path);
	write_demo_gamestate();
	demo.waiting = 1; // nothing more until a non-delta snapshot arrives
}

static void CL_StopRecord_f(void)
{
	if (!demo.rec) {
		Com_Printf("Not recording a demo.\n");
		return;
	}
	CL_DemoStopRecord();
}

static void CL_PlayDemo_f(int timedemo)
{
	if (Cmd_Argc() < 2) {
		Com_Printf("playdemo <demoname>\n");
		return;
	}
	char path[MAX_OSPATH];
	const char *arg = Cmd_Argv(1), *dot = strstr(arg, ".dm_1");
	if (dot && !dot[5])
		snprintf(path, sizeof path, "demos/%s", arg);
	else
		snprintf(path, sizeof path, "demos/%s.dm_1", arg);
	void *data;
	int size = FS_ReadFile(path, &data);
	if (size < 0) {
		char why[MAX_OSPATH + 32];
		snprintf(why, sizeof why, "couldn't open %s", path);
		CL_Drop(why); // ERR_DROP as the original
		return;
	}
	CL_Disconnect_f(); // leave any server/demo first
	demo.data = data;
	demo.size = size;
	demo.pos = 0;
	demo.playing = 1;
	demo.timedemo_frames = demo.timedemo_base = 0;
	demo.timedemo_start = 0;
	cl.timedemo = timedemo;
	cl.state = CA_CONNECTED;
	cl.reliable_sequence = cl.reliable_acknowledge = 0;
	cl.server_command_sequence = 0;
	memset(cl.server_commands, 0, sizeof cl.server_commands);
	UI_CloseAll();
	while (demo.playing && cl.state < CA_PRIMED) // prime: read until the gamestate loads the cgame
		demo_read();
}

static void CL_PlayDemo_f_(void) { CL_PlayDemo_f(0); }
static void CL_TimeDemo_f(void) { CL_PlayDemo_f(1); }

// CL_NextDemo 0x40ed80: run the nextdemo cvar (if any) and clear it
static void CL_NextDemo(void)
{
	char next[MAX_STRING_CHARS];
	SDL_strlcpy(next, Cvar_VariableString("nextdemo"), sizeof next);
	if (!next[0])
		return;
	Cvar_Set("nextdemo", "");
	Cbuf_AddText(next);
	Cbuf_AddText("\n");
}

static void demo_completed(void)
{
	if (cl.timedemo && demo.timedemo_frames && demo.timedemo_start) {
		int ms = (int)(SDL_GetTicks() - demo.timedemo_start);
		if (ms < 1)
			ms = 1;
		Com_Printf("%i frames, %3.1f seconds: %3.1f fps\n", demo.timedemo_frames, ms / 1000.0,
			   demo.timedemo_frames * 1000.0 / ms);
	}
	CL_Disconnect_f(); // frees the data and clears demo.playing; no disconnect packet for a demo
	CL_NextDemo();
}

// called each frame while a demo plays: feed messages to keep a snapshot ahead of the clock
void CL_DemoFrame(void)
{
	if (cl.timedemo) { // no clock, no cap: one snapshot interval per frame
		if (!demo.timedemo_start && cl.snap) {
			demo.timedemo_start = SDL_GetTicks();
			demo.timedemo_base = cl.snap->server_time;
		}
		if (cl.snap) {
			cl.server_time = demo.timedemo_base + demo.timedemo_frames * 50;
			cl.time_set = 1, cl.time_delta = cl.server_time - cl.realtime;
		}
		demo.timedemo_frames++;
		demo_read();
		return;
	}
	for (int guard = 0; demo.playing && guard < 128; guard++) { // catch up to the clock
		if (cl.snap && cl.server_time < cl.snap->server_time)
			break;
		demo_read();
	}
}


void CL_DemoInit(void)
{
	Cmd_AddCommand("record", CL_Record_f);
	Cmd_AddCommand("stoprecord", CL_StopRecord_f);
	Cmd_AddCommand("demo", CL_PlayDemo_f_);
	Cmd_AddCommand("timedemo", CL_TimeDemo_f);
}
