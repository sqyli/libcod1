// libcod1 engine: HTTP(S) downloads for servers that offer them (sv_wwwBaseURL in the
// systeminfo; stock 1.1 servers don't, their files come over UDP). libcurl is loaded at run time
// (SDL_LoadObject): without it HTTP_Begin fails and the caller downloads over UDP. One transfer at
// a time, driven from the client frame through curl's multi interface (no thread).
#include "common.h"
#include <SDL3/SDL_iostream.h>
#include "http.h"
#include <SDL3/SDL_loadso.h>
#include <string.h>

// the few libcurl definitions used (curl.h, stable ABI)
typedef void CURL, CURLM;
typedef struct {
	int msg; // CURLMSG_DONE 1
	CURL *easy;
	union {
		void *whatever;
		int result;
	} data;
} CURLMsg;
enum {
	CURLOPT_WRITEDATA = 10001, CURLOPT_URL = 10002, CURLOPT_USERAGENT = 10018, CURLOPT_LOW_SPEED_LIMIT = 19,
	CURLOPT_LOW_SPEED_TIME = 20, CURLOPT_FAILONERROR = 45, CURLOPT_FOLLOWLOCATION = 52, CURLOPT_MAXREDIRS = 68,
	CURLOPT_CONNECTTIMEOUT = 78, CURLOPT_WRITEFUNCTION = 20011, CURLOPT_PROTOCOLS_STR = 10318,
	CURLOPT_REDIR_PROTOCOLS_STR = 10319, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T = 0x600000 + 15,
};

static struct {
	SDL_SharedObject *lib;
	CURL *(*easy_init)(void);
	int (*easy_setopt)(CURL *, int, ...);
	int (*easy_getinfo)(CURL *, int, ...);
	void (*easy_cleanup)(CURL *);
	const char *(*easy_strerror)(int);
	CURLM *(*multi_init)(void);
	int (*multi_add_handle)(CURLM *, CURL *);
	int (*multi_remove_handle)(CURLM *, CURL *);
	int (*multi_perform)(CURLM *, int *);
	CURLMsg *(*multi_info_read)(CURLM *, int *);
	int (*multi_cleanup)(CURLM *);
	int loaded; // 1 ok, -1 not available
} curl;

static struct {
	CURLM *multi;
	CURL *easy;
	SDL_IOStream *f;
	int64_t got;
	int failed;
} xfer;

static int load(void)
{
	if (curl.loaded)
		return curl.loaded > 0;
	curl.loaded = -1;
	static const char *const names[] = {"libcurl.so.4", "libcurl.so", "libcurl-4.dll", "libcurl.dll", "libcurl.4.dylib"};
	for (size_t i = 0; i < sizeof names / sizeof *names && !curl.lib; i++)
		curl.lib = SDL_LoadObject(names[i]);
	if (!curl.lib) {
		Com_Printf("HTTP downloads: no libcurl (%s)\n", SDL_GetError());
		return 0;
	}
#define F(name) (*(void **)&curl.name = (void *)SDL_LoadFunction(curl.lib, "curl_" #name))
	if (!F(easy_init) || !F(easy_setopt) || !F(easy_getinfo) || !F(easy_cleanup) || !F(easy_strerror) ||
	    !F(multi_init) || !F(multi_add_handle) || !F(multi_remove_handle) || !F(multi_perform) ||
	    !F(multi_info_read) || !F(multi_cleanup)) {
		Com_Printf("HTTP downloads: libcurl lacks %s\n", SDL_GetError());
		SDL_UnloadObject(curl.lib);
		curl.lib = NULL;
		return 0;
	}
#undef F
	curl.loaded = 1;
	return 1;
}

static size_t write_cb(const void *data, size_t size, size_t n, void *user)
{
	(void)user;
	size_t len = size * n;
	if (SDL_WriteIO(xfer.f, data, len) != len)
		return 0; // disk full: curl fails the transfer
	xfer.got += len;
	return len;
}

int HTTP_Begin(const char *url, SDL_IOStream *f)
{
	if (xfer.easy || (Q_stricmpn(url, "http://", 7) && Q_stricmpn(url, "https://", 8)) || !load())
		return 0;
	if (!xfer.multi && !(xfer.multi = curl.multi_init()))
		return 0;
	if (!(xfer.easy = curl.easy_init()))
		return 0;
	xfer.f = f, xfer.got = 0, xfer.failed = 0;
	curl.easy_setopt(xfer.easy, CURLOPT_URL, url);
	curl.easy_setopt(xfer.easy, CURLOPT_PROTOCOLS_STR, "http,https"); // never file:// and the like
	curl.easy_setopt(xfer.easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
	curl.easy_setopt(xfer.easy, CURLOPT_FOLLOWLOCATION, 1L);
	curl.easy_setopt(xfer.easy, CURLOPT_MAXREDIRS, 5L);
	curl.easy_setopt(xfer.easy, CURLOPT_FAILONERROR, 1L); // 404 and such: a failure, not a page saved as the pak
	curl.easy_setopt(xfer.easy, CURLOPT_CONNECTTIMEOUT, 10L);
	curl.easy_setopt(xfer.easy, CURLOPT_LOW_SPEED_LIMIT, 1L); // stalled 30 s: give up
	curl.easy_setopt(xfer.easy, CURLOPT_LOW_SPEED_TIME, 30L);
	curl.easy_setopt(xfer.easy, CURLOPT_USERAGENT, "libcod1");
	curl.easy_setopt(xfer.easy, CURLOPT_WRITEFUNCTION, write_cb);
	curl.easy_setopt(xfer.easy, CURLOPT_WRITEDATA, NULL);
	if (curl.multi_add_handle(xfer.multi, xfer.easy)) {
		curl.easy_cleanup(xfer.easy);
		xfer.easy = NULL;
		return 0;
	}
	return 1;
}

int HTTP_Poll(int64_t *got, int64_t *total)
{
	if (!xfer.easy)
		return -1;
	int running = 0, left, result = -1;
	curl.multi_perform(xfer.multi, &running);
	*got = xfer.got;
	int64_t len = -1;
	curl.easy_getinfo(xfer.easy, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &len);
	*total = len;
	if (running)
		return 0;
	for (CURLMsg *m; (m = curl.multi_info_read(xfer.multi, &left));)
		if (m->msg == 1 && m->easy == xfer.easy) {
			result = m->data.result;
			if (result)
				Com_Printf("HTTP download failed: %s\n", curl.easy_strerror(result));
		}
	HTTP_Abort();
	return result ? -1 : 1;
}

void HTTP_Abort(void)
{
	if (!xfer.easy)
		return;
	curl.multi_remove_handle(xfer.multi, xfer.easy);
	curl.easy_cleanup(xfer.easy);
	xfer.easy = NULL;
}
