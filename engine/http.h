// HTTP(S) downloads (http.c)
#pragma once
struct SDL_IOStream; // SDL_iostream.h
#include <stdint.h>
#include <stdio.h>

int HTTP_Begin(const char *url, struct SDL_IOStream *f);	// 0: no libcurl, not http(s), or one already running
int HTTP_Poll(int64_t *got, int64_t *total); // 0 running, 1 done, -1 failed (total -1: unknown)
void HTTP_Abort(void);
