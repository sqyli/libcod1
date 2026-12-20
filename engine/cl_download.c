// libcod1 engine: the client's downloads (CL_InitDownloads 0x410240, CL_NextDownload 0x410190,
// CL_ParseDownload 0x4162a0): the paks a server names, over UDP (svc_download blocks) or HTTP
// (sv_wwwBaseURL), and the userinfo (CL_CheckUserinfo 0x4111c0, the download rate boost)
#include <SDL3/SDL.h>
#include "cl_local.h"

static void udp_download(void);

static struct {
	char list[MAX_STRING_CHARS]; // "@remote@local@remote@local..." still to fetch
	char remote[MAX_QPATH * 2], local[MAX_QPATH * 2], tmp[MAX_QPATH * 2 + 4];
	SDL_IOStream *f;
	int block, count, size, active, downloaded, shown;
	int http; // the file comes over HTTP (http_download_frame)
} dl;

static void set_int(const char *cvar, int v)
{
	char n[16];
	snprintf(n, sizeof n, "%d", v);
	Cvar_Set(cvar, n);
}

static void next_download(void)
{
	char *p = dl.list[0] == '@' ? dl.list + 1 : dl.list, *at = strchr(p, '@');
	if (!*dl.list || !at) {
		CL_DownloadsComplete();
		return;
	}
	*at = 0;
	char *local = at + 1, *end = strchr(local, '@');
	if (end)
		*end = 0;
	SDL_strlcpy(dl.remote, p, sizeof dl.remote);
	SDL_strlcpy(dl.local, local, sizeof dl.local);
	if (end)
		memmove(dl.list, end + 1, strlen(end + 1) + 1);
	else
		dl.list[0] = 0;
	// CL_BeginDownload (0x4100d0)
	Com_Printf("***** CL_BeginDownload *****\nLocalname: %s\nRemotename: %s\n****************************\n", dl.local, dl.remote);
	snprintf(dl.tmp, sizeof dl.tmp, "%s.tmp", dl.local);
	Cvar_Set("cl_downloadName", dl.remote);
	Cvar_Set("cl_downloadSize", "0");
	Cvar_Set("cl_downloadCount", "0");
	set_int("cl_downloadTime", cl.realtime); // the connect screen's rate
	dl.block = dl.count = dl.size = dl.shown = 0;
	dl.downloaded = 1;
	// ext: a server with sv_wwwBaseURL (in systeminfo; a serverinfo one, `sets`, too) has
	// its files at <url>/<game>/<pak>.pk3
	const char *base = Info_ValueForKey(cl.configstrings[1] ? cl.configstrings[1] : "", "sv_wwwBaseURL");
	if (!*base)
		base = Info_ValueForKey(cl.configstrings[0] ? cl.configstrings[0] : "", "sv_wwwBaseURL");
	if (*base && Cvar_VariableIntegerValue("cl_wwwDownload") && (dl.f = FS_HomeOpenWrite(dl.tmp))) {
		char url[MAX_STRING_CHARS];
		size_t n = strlen(base);
		snprintf(url, sizeof url, "%.*s/%s", (int)(n && base[n - 1] == '/' ? n - 1 : n), base, dl.remote);
		if (HTTP_Begin(url, dl.f)) {
			Com_Printf("HTTP download: %s\n", url);
			dl.http = 1;
			return;
		}
		SDL_CloseIO(dl.f);
		dl.f = NULL;
	}
	udp_download();
}

// CL_CheckUserinfo 0x4111c0: a changed userinfo cvar (name, rate, snaps...) goes to the server. Ours
// also asks for rate 90000 (the most a 1.1 server takes) while a UDP download runs, from a rate of
// 25000 or more: 3 blocks a
// snapshot instead of 1 at 25000 (~120 KB/s instead of 40), the player's rate back after
void CL_CheckUserinfo(void)
{
	static int boosted;
	if (cl.state < CA_CONNECTED || CL_DemoPlaying())
		return;
	if (dl.active != boosted)
		boosted = dl.active, cvar_modified_flags |= CVAR_USERINFO;
	if (!(cvar_modified_flags & CVAR_USERINFO))
		return;
	cvar_modified_flags &= ~CVAR_USERINFO;
	char info[MAX_INFO_STRING], cmd[MAX_STRING_CHARS];
	SDL_strlcpy(info, Cvar_InfoString(CVAR_USERINFO), sizeof info);
	int rate = Cvar_VariableIntegerValue("rate"); // a broadband rate (LAN/Cable/xDSL) only: a low one is the player's choice
	if (boosted && rate >= 25000 && rate < 90000)
		Info_SetValueForKey(info, "rate", "90000");
	snprintf(cmd, sizeof cmd, "userinfo \"%s\"", info);
	CL_AddReliableCommand(cmd);
}

static void udp_download(void)
{
	char cmd[MAX_STRING_CHARS];
	snprintf(cmd, sizeof cmd, "download %s", dl.remote);
	CL_AddReliableCommand(cmd);
	dl.active = 1;
}

// the HTTP transfer, each client frame: done: the next file; failed: this one over UDP
static void http_download_frame(void)
{
	int64_t got, total;
	int r = HTTP_Poll(&got, &total);
	set_int("cl_downloadCount", (int)got);
	if (total > 0)
		set_int("cl_downloadSize", (int)total);
	if (!r)
		return;
	dl.http = 0;
	SDL_CloseIO(dl.f);
	dl.f = NULL;
	if (r < 0) {
		Com_Printf("HTTP download of %s failed: over UDP\n", dl.remote);
		udp_download();
		return;
	}
	if (!FS_HomeRename(dl.tmp, dl.local))
		Com_Printf("WARNING: can't rename %s to %s\n", dl.tmp, dl.local);
	Cvar_Set("cl_downloadName", "");
	next_download();
}

// the server's referenced paks we lack: fetched when cl_allowDownload, else listed
void CL_InitDownloads(void)
{
	char missing[MAX_STRING_CHARS];
	if (CL_DemoPlaying()) { // no server to download from
		CL_DownloadsComplete();
		return;
	}
	if (Cvar_VariableIntegerValue("cl_allowDownload")) {
		if (FS_ComparePaks(dl.list, sizeof dl.list, 1)) {
			Com_Printf("Need paks: %s\n", dl.list);
			next_download();
			return;
		}
	} else if (FS_ComparePaks(missing, sizeof missing, 0))
		Com_Printf("You are missing some files referenced by the server:\n%s"
			   "Go to the settings menu to turn on autodownload, or get the file elsewhere\n\n", missing);
	CL_DownloadsComplete();
}

// svc_download: block (short; block 0 first has the size, a long: negative = an error string),
// length (short), data. Each block answers "nextdl <n>", a later block than expected "retransdl";
// an empty block ends the file
void CL_ParseDownload(msg_t *m)
{
	int block = MSG_ReadShort(m);
	if (!block) {
		dl.size = MSG_ReadLong(m);
		set_int("cl_downloadSize", dl.size);
		if (dl.size < 0) { // a refusal: "EXE_AUTODL_...\x15<file>", localized (Com_Error 0x435a40 drops us)
			CL_Drop(Loc_String(MSG_ReadString(m)));
			return;
		}
	}
	int len = MSG_ReadShort(m);
	static uint8_t data[MAX_MSGLEN];
	for (int i = 0; i < len && i < (int)sizeof data; i++)
		data[i] = MSG_ReadByte(m);
	char cmd[64];
	if (block != dl.block) {
		Com_Printf("CL_ParseDownload: Expected block %d, got %d\n", dl.block, block);
		if (block > dl.block) {
			snprintf(cmd, sizeof cmd, "retransdl %d", dl.block);
			CL_AddReliableCommand(cmd);
		}
		return;
	}
	if (!dl.f) {
		if (!dl.active) {
			Com_DPrintf("Server sending download, but no download was requested\n");
			CL_AddReliableCommand("stopdl");
			return;
		}
		if (!(dl.f = FS_HomeOpenWrite(dl.tmp))) {
			Com_DPrintf("Could not create %s\n", dl.tmp);
			CL_AddReliableCommand("stopdl");
			dl.active = 0;
			next_download();
			return;
		}
	}
	if (len > 0)
		SDL_WriteIO(dl.f, data, len);
	snprintf(cmd, sizeof cmd, "nextdl %d", dl.block);
	CL_AddReliableCommand(cmd);
	dl.count += len > 0 ? len : 0;
	dl.block++;
	set_int("cl_downloadCount", dl.count);
	if (dl.size > 0 && dl.count * 10 / dl.size > dl.shown) // ponytail: progress in the console, no download screen
		Com_Printf("%s: %d%%\n", dl.local, (dl.shown = dl.count * 10 / dl.size) * 10);
	if (len > 0)
		return;
	SDL_CloseIO(dl.f);
	dl.f = NULL, dl.active = 0;
	if (!FS_HomeRename(dl.tmp, dl.local))
		Com_Printf("WARNING: can't rename %s to %s\n", dl.tmp, dl.local);
	Cvar_Set("cl_downloadName", "");
	next_download();
}


// each client frame: an HTTP transfer under way
void CL_DownloadFrame(void)
{
	if (dl.http)
		http_download_frame();
}

// a disconnect: the HTTP transfer stops (a UDP one ends with the connection)
void CL_AbortDownload(void)
{
	if (dl.http) {
		HTTP_Abort();
		SDL_CloseIO(dl.f);
		dl.f = NULL, dl.http = 0;
	}
}

// 1 once after files were fetched (the file system restarts, the server hears donedl)
int CL_TakeDownloaded(void)
{
	int d = dl.downloaded;
	dl.downloaded = 0;
	return d;
}
