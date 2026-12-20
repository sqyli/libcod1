// Windows paths map onto the host filesystem: drive letter dropped, "\" -> "/",
// each component matched case-insensitively ("Main" vs "main")
#define _GNU_SOURCE
#include "win.h"
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

const char *host_path(const char *win)
{
	static __thread char out[4096];
	if (win[0] && win[1] == ':')
		win += 2;
	size_t n = 0;
	if (*win == '\\' || *win == '/')
		out[n++] = '/';

	while (*win) {
		while (*win == '\\' || *win == '/')
			win++;
		size_t len = strcspn(win, "\\/");
		if (!len)
			break;
		if (n && out[n - 1] != '/')
			out[n++] = '/';
		if (n + len >= sizeof out)
			break;
		memcpy(out + n, win, len);
		out[n + len] = 0;
		win += len;

		struct stat st;
		if (stat(n ? out : out + n, &st)) {
			// try a case-insensitive match in the parent directory
			char parent[4096];
			memcpy(parent, out, n);
			parent[n] = 0;
			DIR *d = opendir(n ? parent : ".");
			if (d) {
				for (struct dirent *e; (e = readdir(d));)
					if (strlen(e->d_name) == len && !strncasecmp(e->d_name, out + n, len)) {
						memcpy(out + n, e->d_name, len);
						break;
					}
				closedir(d);
			}
		}
		n += len;
	}
	out[n] = 0;
	return n ? out : ".";
}

// host path -> "C:\..." form
void win_path(const char *host, char *out, size_t size)
{
	snprintf(out, size, "C:%s", host);
	for (char *p = out; *p; p++)
		if (*p == '/')
			*p = '\\';
}
