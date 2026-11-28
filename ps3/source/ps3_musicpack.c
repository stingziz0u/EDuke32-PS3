/*
 * Copyright (C) 2026 the EDuke32-PS3 contributors
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at
 * your option) any later version.
 *
 * =======================================================================
 *
 * Music packs: recordings of the soundtrack (the SC-55 ones of
 * sc55.duke4.net, or any other) played instead of the MIDI, as in
 * CrispyCell.
 *
 *  - Where: USRDIR/music-packs/, USRDIR/music/ (where EDuke32 itself
 *    looks; its own search is off: it played them whatever the synth)
 *    and /dev_hdd0/data/eduke32/music/ (one
 *    folder for Duke and Shadow Warrior: their songs have different
 *    names), the songs straight in them or one folder per pack in them
 *    ("duke3d-ogg", "nwinter"...). Found by the name of the MIDI file
 *    the game asks for: grabbag.mid -> grabbag.ogg / .flac / .mp3, any
 *    case. A song no pack has plays as MIDI, with the synth chosen.
 *  - Sound (Setup) > Music synth: Original / SoundFont / Music pack, in
 *    both games (the last only with a pack installed; its missing songs
 *    play on the synth chosen before).
 *  - Ogg Vorbis (stb_vorbis.c, public domain), FLAC (dr_flac.h, public
 *    domain / MIT-0) and MP3 (minimp3.h, CC0). The loop tags of the Ogg
 *    and FLAC packs (LOOP_START / LOOP_END, LOOPSTART / LOOPLENGTH) are
 *    honoured: the song loops from there, seamless. MP3 has none: it
 *    starts over.
 *  - MEMORY: each song is read whole into memory when it starts, if it
 *    fits with 24 MB to spare (the OGG and MP3 packs always; the FLAC one
 *    of Duke is a gigabyte, 233c.flac alone 48 MB: with a SoundFont
 *    loaded too it may not), so nothing is read from the drive while it
 *    plays (patch 51). One that doesn't fit is read from the file a bit at
 *    a time instead. Either way a thread of its own decodes into a ring of
 *    1.4 s of PCM, and the mixer takes blocks from the ring (a demand-fed
 *    voice of audiolib).
 *
 * =======================================================================
 */

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>

#include <ppu-types.h>
#include <sys/thread.h>
#include <ppu-lv2.h>
#include <malloc.h>

#include "ps3_platform.h"
#include "ps3_musicpack.h"

#define MINIMP3_IMPLEMENTATION
#define MINIMP3_NO_SIMD
#define MINIMP3_ONLY_MP3
#include "minimp3.h"

/* floats out (the integer conversion's fast path depends on the byte
   order); from a FILE of ours */
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_NO_INTEGER_CONVERSION
#define get_bits stbv_get_bits      /* minimp3 has a static one too */
#include "stb_vorbis.c"
#undef get_bits

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_SIMD
#include "dr_flac.h"

int32_t ps3_musicpack_on = 1;

#define PACK_ROOT    PS3_USRDIR "/music-packs"
#define PACK_MUSIC   PS3_USRDIR "/music"       /* where EDuke32 itself looks */
#define PACK_SHARED  "/dev_hdd0/data/eduke32/music"

/* ================================================================ */
/* The songs in the packs                                           */
/* ================================================================ */

#define MAX_SONGS 2048

typedef struct
{
	char base[48];      /* "grabbag": lower case, no extension */
	char *path;
} song_t;

static song_t songs[MAX_SONGS];
static int num_songs = -1;      /* -1: not scanned yet */

static int
IsAudio(const char *name, char *base, size_t size)
{
	const char *dot = strrchr(name, '.');
	size_t n, i;

	if (!dot || (strcasecmp(dot, ".ogg") && strcasecmp(dot, ".flac") && strcasecmp(dot, ".mp3")))
	{
		return 0;
	}

	n = (size_t)(dot - name);

	if (n == 0 || n >= size)
	{
		return 0;
	}

	for (i = 0; i < n; i++)
	{
		base[i] = (char)tolower((unsigned char)name[i]);
	}

	base[n] = '\0';
	return 1;
}

static int
CompareNames(const void *a, const void *b)
{
	return strcasecmp(*(char *const *)a, *(char *const *)b);
}

/* The songs straight in dir and, at depth 0, in each folder in it
   (one per pack), in alphabetical order. */
static void
ScanDir(const char *dir, int depth)
{
	char *names[512];
	int n = 0, i;
	struct dirent *de;
	DIR *d = opendir(dir);

	if (!d)
	{
		return;
	}

	while ((de = readdir(d)) != NULL && n < 512)
	{
		if (de->d_name[0] != '.')
		{
			names[n++] = strdup(de->d_name);
		}
	}

	closedir(d);
	qsort(names, n, sizeof(names[0]), CompareNames);

	/* the songs first, then the folders */
	for (i = 0; i < n; i++)
	{
		char base[48];

		if (names[i] && IsAudio(names[i], base, sizeof(base)) && num_songs < MAX_SONGS)
		{
			char path[1024];

			snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
			strcpy(songs[num_songs].base, base);
			songs[num_songs].path = strdup(path);
			num_songs++;
		}
	}

	for (i = 0; i < n; i++)
	{
		char path[1024];
		struct stat st;

		if (!names[i])
		{
			continue;
		}

		snprintf(path, sizeof(path), "%s/%s", dir, names[i]);

		if (depth == 0 && stat(path, &st) == 0 && S_ISDIR(st.st_mode))
		{
			ScanDir(path, 1);
		}

		free(names[i]);
	}
}

static int num_sf2;

static void
Scan(void)
{
	int i, root, music;

	for (i = 0; i < num_songs; i++)
	{
		free(songs[i].path);
	}

	num_songs = 0;

	/* made here as well as by the PKG: the shared one isn't in the PKG */
	mkdir(PACK_ROOT, 0777);
	mkdir("/dev_hdd0/data", 0777);
	mkdir("/dev_hdd0/data/eduke32", 0777);
	mkdir(PACK_SHARED, 0777);

	ScanDir(PACK_ROOT, 0);
	root = num_songs;
	ScanDir(PACK_MUSIC, 0);
	music = num_songs - root;
	ScanDir(PACK_SHARED, 0);

	/* the SoundFonts: what audiolib's SF2 driver would find (USRDIR) */
	{
		DIR *d = opendir(PS3_USRDIR);
		struct dirent *de;

		num_sf2 = 0;

		while (d && (de = readdir(d)) != NULL)
		{
			const char *dot = strrchr(de->d_name, '.');

			if (dot && !strcasecmp(dot, ".sf2"))
			{
				num_sf2++;
			}
		}

		if (d)
		{
			closedir(d);
		}
	}

	PS3_Log("[music] packs: %d songs in %s, %d in %s, %d in %s; %d SoundFont(s) in USRDIR", root, PACK_ROOT,
			music, PACK_MUSIC, num_songs - root - music, PACK_SHARED, num_sf2);
}

void
PS3_MusicPack_Rescan(void)
{
	num_songs = -1;
}

int
PS3_MusicPack_Count(void)
{
	if (num_songs < 0)
	{
		Scan();
	}

	return num_songs;
}

int
PS3_MusicPack_SoundFonts(void)
{
	if (num_songs < 0)
	{
		Scan();
	}

	return num_sf2;
}

/* The pack song for a MIDI file name, or NULL. */
static const char *
Find(const char *name)
{
	const char *s = strrchr(name, '/');
	char base[48];
	size_t i, n;
	int k;

	if (num_songs < 0)
	{
		Scan();
	}

	s = s ? s + 1 : name;
	n = strcspn(s, ".");

	if (n == 0 || n >= sizeof(base))
	{
		return NULL;
	}

	for (i = 0; i < n; i++)
	{
		base[i] = (char)tolower((unsigned char)s[i]);
	}

	base[n] = '\0';

	for (k = 0; k < num_songs; k++)
	{
		if (!strcmp(songs[k].base, base))
		{
			return songs[k].path;
		}
	}

	return NULL;
}

/* ================================================================ */
/* One song: a file and its decoder                                 */
/* ================================================================ */

enum { K_NONE, K_OGG, K_FLAC, K_MP3 };

#define MP3_BUF (32 * 1024)

typedef struct
{
	int kind;
	FILE *f;
	char *fbuf;                 /* the FILE's buffer: few, big reads */
	unsigned rate;
	int channels;

	stb_vorbis *ogg;
	drflac *flac;

	mp3dec_t mp3;
	unsigned char *mbuf;
	int mlen, mpos, meof;
	long mstart;                /* after the ID3 tag */
	mp3d_sample_t mpcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
	int mpcm_n, mpcm_pos;

	unsigned char *mem;         /* the whole file, when it fit (else NULL: from f) */
	size_t memlen, mempos;

	long long pos;              /* frames decoded since the start */
	long long loop_start, loop_end;   /* frames; loop_end -1: the end */
} stream_t;

static stream_t st;

/* The song's bytes: from memory when it was read whole, else the file. */
static size_t
IoRead(void *out, size_t bytes)
{
	if (st.mem)
	{
		size_t const left = st.memlen - st.mempos;

		if (bytes > left)
		{
			bytes = left;
		}

		memcpy(out, st.mem + st.mempos, bytes);
		st.mempos += bytes;
		return bytes;
	}

	return fread(out, 1, bytes, st.f);
}

static int
IoSeek(long offset, int whence)
{
	if (st.mem)
	{
		long long to = (whence == SEEK_SET) ? offset : (whence == SEEK_END) ? (long long)st.memlen + offset :
					   (long long)st.mempos + offset;

		if (to < 0 || to > (long long)st.memlen)
		{
			return -1;
		}

		st.mempos = (size_t)to;
		return 0;
	}

	return fseek(st.f, offset, whence);
}

static long
IoTell(void)
{
	return st.mem ? (long)st.mempos : ftell(st.f);
}

/* What the process has left: the system's free memory and the heap's. */
typedef struct { u32 total; u32 available; } user_mem_t;

static s32
UserMemory(user_mem_t *info)
{
	lv2syscall1(352, (u64)(uintptr_t)info);
	return_to_user_prog(s32);
}

static size_t
FreeMemory(void)
{
	struct mallinfo const mi = mallinfo();
	user_mem_t um = { 0, 0 };

	UserMemory(&um);
	return (size_t)um.available + (size_t)mi.fordblks;
}

/* A loop tag value: frames ("441000") or a time ("1:23.5", "83.5"). */
static long long
LoopTagFrames(const char *value, unsigned rate)
{
	double secs = 0.0, part;
	const char *p = value;

	if (!strchr(value, ':') && !strchr(value, '.'))
	{
		return atoll(value);
	}

	for (;;)
	{
		part = strtod(p, (char **)&p);

		if (*p == ':')
		{
			secs = (secs + part) * 60.0;
			p++;
		}
		else
		{
			secs += part;
			break;
		}
	}

	return (long long)(secs * rate);
}

/* One Vorbis comment "KEY=value" of len bytes (Ogg or FLAC). */
static void
LoopTag(const char *kv, size_t len, long long *length)
{
	char buf[128];
	const char *eq;
	size_t n;

	if (len >= sizeof(buf))
	{
		return;
	}

	memcpy(buf, kv, len);
	buf[len] = '\0';

	if (!(eq = strchr(buf, '=')))
	{
		return;
	}

	n = (size_t)(eq - buf);

	if (n == 10 && !strncasecmp(buf, "LOOP_START", n))
	{
		st.loop_start = LoopTagFrames(eq + 1, st.rate);
	}
	else if (n == 8 && !strncasecmp(buf, "LOOP_END", n))
	{
		st.loop_end = LoopTagFrames(eq + 1, st.rate);
	}
	else if (n == 9 && !strncasecmp(buf, "LOOPSTART", n))
	{
		st.loop_start = atoll(eq + 1);
	}
	else if (n == 10 && !strncasecmp(buf, "LOOPLENGTH", n))
	{
		*length = atoll(eq + 1);
	}
}

static void
LoopTagsEnd(long long length)
{
	if (length > 0)
	{
		st.loop_end = st.loop_start + length;
	}

	if (st.loop_start < 0)
	{
		st.loop_start = 0;
	}

	if (st.loop_end >= 0 && st.loop_end <= st.loop_start)
	{
		st.loop_end = -1;
	}
}

/* FLAC: through our FILE */
static size_t
FlacRead(void *user, void *out, size_t bytes)
{
	(void)user;
	return IoRead(out, bytes);
}

static drflac_bool32
FlacSeek(void *user, int offset, drflac_seek_origin origin)
{
	(void)user;
	return IoSeek(offset, origin == DRFLAC_SEEK_SET ? SEEK_SET :
				  origin == DRFLAC_SEEK_END ? SEEK_END : SEEK_CUR) == 0;
}

static drflac_bool32
FlacTell(void *user, drflac_int64 *cursor)
{
	(void)user;
	*cursor = IoTell();
	return *cursor >= 0;
}

static long long flac_length;

static void
FlacMeta(void *user, drflac_metadata *m)
{
	(void)user;

	if (m->type == DRFLAC_METADATA_BLOCK_TYPE_STREAMINFO)
	{
		st.rate = m->data.streaminfo.sampleRate;
	}
	else if (m->type == DRFLAC_METADATA_BLOCK_TYPE_VORBIS_COMMENT && st.rate > 0)
	{
		drflac_vorbis_comment_iterator it;
		const char *kv;
		drflac_uint32 len;

		drflac_init_vorbis_comment_iterator(&it, m->data.vorbis_comment.commentCount,
											m->data.vorbis_comment.pComments);

		while ((kv = drflac_next_vorbis_comment(&it, &len)) != NULL)
		{
			LoopTag(kv, len, &flac_length);
		}
	}
}

/* MP3: the input buffer kept at least half full */
static void
Mp3Fill(void)
{
	if (st.mpos > 0)
	{
		memmove(st.mbuf, st.mbuf + st.mpos, (size_t)(st.mlen - st.mpos));
		st.mlen -= st.mpos;
		st.mpos = 0;
	}

	if (!st.meof && st.mlen < MP3_BUF)
	{
		size_t got = IoRead(st.mbuf + st.mlen, (size_t)(MP3_BUF - st.mlen));

		st.mlen += (int)got;

		if (got == 0)
		{
			st.meof = 1;
		}
	}
}

/* Size of an ID3v2 tag at the start of the file, 0 if none. */
static long
Id3Size(void)
{
	unsigned char h[10];

	if (IoRead(h, 10) != 10 || memcmp(h, "ID3", 3))
	{
		return 0;
	}

	return 10 + (((long)(h[6] & 0x7f) << 21) | ((long)(h[7] & 0x7f) << 14) |
				 ((long)(h[8] & 0x7f) << 7) | (h[9] & 0x7f)) + ((h[5] & 0x10) ? 10 : 0);
}

static void
Mp3Restart(void)
{
	IoSeek(st.mstart, SEEK_SET);
	mp3dec_init(&st.mp3);
	st.mlen = st.mpos = st.meof = 0;
	st.mpcm_n = st.mpcm_pos = 0;
}

/* The next MP3 frame into mpcm: 0 at the end. */
static int
Mp3Frame(void)
{
	mp3dec_frame_info_t info;
	int tries;

	for (tries = 0; tries < 64; tries++)
	{
		int samples;

		if (st.mlen - st.mpos < MP3_BUF / 2)
		{
			Mp3Fill();
		}

		if (st.mlen - st.mpos <= 0)
		{
			return 0;
		}

		samples = mp3dec_decode_frame(&st.mp3, st.mbuf + st.mpos, st.mlen - st.mpos, st.mpcm, &info);

		if (info.frame_bytes == 0)
		{
			if (st.meof)
			{
				return 0;
			}

			Mp3Fill();
			continue;
		}

		st.mpos += info.frame_bytes;

		if (samples > 0)
		{
			if (!st.rate)
			{
				st.rate = (unsigned)info.hz;
				st.channels = info.channels;
			}

			st.mpcm_n = samples;
			st.mpcm_pos = 0;
			return 1;
		}
	}

	return 0;
}

static void
StreamClose(void)
{
	if (st.ogg)
	{
		stb_vorbis_close(st.ogg);
	}

	if (st.flac)
	{
		drflac_close(st.flac);
	}

	if (st.f)
	{
		fclose(st.f);
	}

	free(st.fbuf);
	free(st.mbuf);
	free(st.mem);
	memset(&st, 0, sizeof(st));
}

static int
StreamOpen(const char *path)
{
	const char *dot = strrchr(path, '.');

	memset(&st, 0, sizeof(st));
	st.loop_end = -1;

	if (!(st.f = fopen(path, "rb")))
	{
		return 0;
	}

	if ((st.fbuf = (char *)malloc(64 * 1024)) != NULL)
	{
		setvbuf(st.f, st.fbuf, _IOFBF, 64 * 1024);
	}

	/* the whole song into memory if it fits with 24 MB to spare: nothing
	   read from the drive while it plays */
	{
		long size = -1;

		if (fseek(st.f, 0, SEEK_END) == 0)
		{
			size = ftell(st.f);
		}

		fseek(st.f, 0, SEEK_SET);

		if (size > 0 && (size_t)size + 24 * 1024 * 1024 <= FreeMemory() &&
			(st.mem = (unsigned char *)malloc((size_t)size)) != NULL)
		{
			if (fread(st.mem, 1, (size_t)size, st.f) == (size_t)size)
			{
				st.memlen = (size_t)size;
				fclose(st.f);
				st.f = NULL;
				free(st.fbuf);
				st.fbuf = NULL;
			}
			else
			{
				free(st.mem);
				st.mem = NULL;
				fseek(st.f, 0, SEEK_SET);
			}
		}

		if (!st.mem)
		{
			PS3_Log("[music] %s: %ld KB, read from the drive as it plays (not enough memory to load it whole)",
					path, size / 1024);
		}
	}

	if (!strcasecmp(dot, ".ogg"))
	{
		int err = 0;
		long long length = -1;

		st.kind = K_OGG;
		st.ogg = st.mem ? stb_vorbis_open_memory(st.mem, (int)st.memlen, &err, NULL) :
				 stb_vorbis_open_file(st.f, 0, &err, NULL);

		if (!st.ogg)
		{
			PS3_Log("[music] %s: not Ogg Vorbis or damaged (stb_vorbis error %d)", path, err);
			StreamClose();
			return 0;
		}

		{
			stb_vorbis_info const vi = stb_vorbis_get_info(st.ogg);
			stb_vorbis_comment const c = stb_vorbis_get_comment(st.ogg);
			int i;

			st.rate = vi.sample_rate;
			st.channels = vi.channels;

			for (i = 0; i < c.comment_list_length; i++)
			{
				LoopTag(c.comment_list[i], strlen(c.comment_list[i]), &length);
			}
		}

		LoopTagsEnd(length);
	}
	else if (!strcasecmp(dot, ".flac"))
	{
		st.kind = K_FLAC;
		flac_length = -1;
		st.flac = drflac_open_with_metadata(FlacRead, FlacSeek, FlacTell, FlacMeta, NULL, NULL);

		if (!st.flac)
		{
			PS3_Log("[music] %s: not FLAC or damaged", path);
			StreamClose();
			return 0;
		}

		st.rate = st.flac->sampleRate;
		st.channels = st.flac->channels;
		LoopTagsEnd(flac_length);
	}
	else
	{
		st.kind = K_MP3;
		st.mstart = Id3Size();

		if (!(st.mbuf = (unsigned char *)malloc(MP3_BUF)))
		{
			StreamClose();
			return 0;
		}

		Mp3Restart();

		if (!Mp3Frame())   /* its rate is in its frames */
		{
			PS3_Log("[music] %s: not MP3 or damaged", path);
			StreamClose();
			return 0;
		}
	}

	if (st.rate < 8000 || st.rate > 96000 || st.channels < 1)
	{
		PS3_Log("[music] %s: %u Hz, %d channels: not played", path, st.rate, st.channels);
		StreamClose();
		return 0;
	}

	return 1;
}

/* Up to n frames, stereo, native byte order. 0 at the end. */
static int
StreamDecode(int16_t *out, int n)
{
	int got = 0, i;

	switch (st.kind)
	{
		case K_OGG:
		{
			float buf[2 * 1024];
			int const ch = st.channels >= 2 ? 2 : 1;

			if (n > 1024)
			{
				n = 1024;
			}

			got = stb_vorbis_get_samples_float_interleaved(st.ogg, ch, buf, n * ch);

			for (i = 0; i < got; i++)
			{
				float l = buf[i * ch], r = buf[i * ch + ch - 1];

				l = l > 1.0f ? 1.0f : (l < -1.0f ? -1.0f : l);
				r = r > 1.0f ? 1.0f : (r < -1.0f ? -1.0f : r);
				out[i * 2] = (int16_t)(l * 32767.0f);
				out[i * 2 + 1] = (int16_t)(r * 32767.0f);
			}

			break;
		}

		case K_FLAC:
		{
			static int16_t buf[1024 * 8];
			int const ch = st.channels > 8 ? 8 : st.channels;

			if (n > 1024)
			{
				n = 1024;
			}

			got = (int)drflac_read_pcm_frames_s16(st.flac, (drflac_uint64)n, buf);

			for (i = 0; i < got; i++)
			{
				out[i * 2] = buf[i * ch];
				out[i * 2 + 1] = buf[i * ch + (ch >= 2 ? 1 : 0)];
			}

			break;
		}

		case K_MP3:
			while (got < n)
			{
				int const ch = st.channels >= 2 ? 2 : 1;

				if (st.mpcm_pos >= st.mpcm_n && !Mp3Frame())
				{
					break;
				}

				while (got < n && st.mpcm_pos < st.mpcm_n)
				{
					mp3d_sample_t const *s = &st.mpcm[st.mpcm_pos * ch];

					out[got * 2] = s[0];
					out[got * 2 + 1] = s[ch - 1];
					got++;
					st.mpcm_pos++;
				}
			}

			break;
	}

	return got;
}

/* Back to frame 'to'. 0 if that can't be done. */
static int
StreamSeek(long long to)
{
	switch (st.kind)
	{
		case K_OGG:
			if (!stb_vorbis_seek(st.ogg, (unsigned)to))
			{
				return 0;
			}

			break;

		case K_FLAC:
			if (!drflac_seek_to_pcm_frame(st.flac, (drflac_uint64)to))
			{
				return 0;
			}

			break;

		case K_MP3:
		{
			/* no index: from the start, decoding what comes before */
			int16_t skip[2 * 1024];
			long long left = to;

			Mp3Restart();

			while (left > 0)
			{
				int const n = StreamDecode(skip, left > 1024 ? 1024 : (int)left);

				if (n <= 0)
				{
					return 0;
				}

				left -= n;
			}

			break;
		}
	}

	st.pos = to;
	return 1;
}

/* ================================================================ */
/* The ring and the decoding thread                                 */
/* ================================================================ */

#define RING_FRAMES  65536                 /* 1.4 s at 48 kHz; a power of 2 */
#define BLOCK_FRAMES 1024
#define CHUNK_FRAMES 1024

static int16_t ring[RING_FRAMES * 2];      /* little endian, as audiolib mixes it */
static volatile uint32_t ring_w, ring_r;
static int16_t block[BLOCK_FRAMES * 2];
static volatile int thread_quit, stream_open, stream_ended;
static sys_ppu_thread_t thread_id;
static unsigned underruns;

static inline int16_t
LE16(int16_t v)
{
	uint16_t const u = (uint16_t)v;
	return (int16_t)((u >> 8) | (u << 8));
}

/* Decodes into the ring while it has room for a chunk. 0 when the song
   can't go on (an error, a loop that gives nothing). */
static int
Fill(int max_frames)
{
	int16_t buf[CHUNK_FRAMES * 2];
	int done = 0, empty = 0;

	while (done < max_frames)
	{
		uint32_t const space = RING_FRAMES - (ring_w - ring_r);
		long long want = CHUNK_FRAMES;
		int n = 0, i;

		if (space < CHUNK_FRAMES)
		{
			break;
		}

		if (st.loop_end >= 0 && st.pos + want > st.loop_end)
		{
			want = st.loop_end - st.pos;
		}

		if (want > 0)
		{
			n = StreamDecode(buf, (int)want);
		}

		if (n > 0)
		{
			uint32_t w = ring_w;

			for (i = 0; i < n; i++, w++)
			{
				uint32_t const k = (w & (RING_FRAMES - 1)) * 2;

				ring[k] = LE16(buf[i * 2]);
				ring[k + 1] = LE16(buf[i * 2 + 1]);
			}

			__sync_synchronize();   /* the frames before the index */
			ring_w = w;
			st.pos += n;
			done += n;
			empty = 0;
		}

		/* the end of the song or of its loop: back to the loop start */
		if (n <= 0 || (st.loop_end >= 0 && st.pos >= st.loop_end))
		{
			if (n <= 0 && ++empty >= 2)
			{
				return 0;
			}

			if (!StreamSeek(st.loop_start) && !StreamSeek(0))
			{
				return 0;
			}
		}
	}

	return 1;
}

static void
Thread(void *arg)
{
	(void)arg;

	while (!thread_quit)
	{
		if (!stream_ended && !Fill(1 << 30))
		{
			PS3_Log("[music] pack song: can't go on (decoding or seeking failed)");
			stream_ended = 1;
		}

		usleep(10000);   /* 1.4 s in the ring: no hurry */
	}

	sysThreadExit(0);
}

void
PS3_MusicPack_Feed(const char **ptr, uint32_t *length, void *userdata)
{
	uint32_t const w = ring_w;
	uint32_t r = ring_r, n, i;

	(void)userdata;
	__sync_synchronize();   /* the index before the frames */

	n = w - r;

	if (n > BLOCK_FRAMES)
	{
		n = BLOCK_FRAMES;
	}
	else if (n < BLOCK_FRAMES && stream_open && !stream_ended)
	{
		underruns++;
	}

	for (i = 0; i < n; i++, r++)
	{
		uint32_t const k = (r & (RING_FRAMES - 1)) * 2;

		block[i * 2] = ring[k];
		block[i * 2 + 1] = ring[k + 1];
	}

	if (n < BLOCK_FRAMES)
	{
		memset(&block[n * 2], 0, (BLOCK_FRAMES - n) * 4);
	}

	__sync_synchronize();
	ring_r = r;

	*ptr = (const char *)block;
	*length = BLOCK_FRAMES;   /* frames, as audiolib counts BlockLength */
}

void
PS3_MusicPack_Close(void)
{
	if (!stream_open)
	{
		return;
	}

	thread_quit = 1;

	{
		u64 code;
		sysThreadJoin(thread_id, &code);
	}

	if (underruns)
	{
		PS3_Log("[music] pack song stopped: the decoder fell behind %u times", underruns);
	}

	StreamClose();
	stream_open = 0;
}

int
PS3_MusicPack_Has(const char *name)
{
	return ps3_musicpack_on && name && Find(name) != NULL;
}

int
PS3_MusicPack_Open(const char *name, int *rate)
{
	static const char *const kinds[] = { "", "Ogg", "FLAC", "MP3" };
	const char *path;

	if (!ps3_musicpack_on || !name || !(path = Find(name)))
	{
		return 0;
	}

	PS3_MusicPack_Close();

	if (!StreamOpen(path))
	{
		return 0;
	}

	ring_w = ring_r = 0;
	thread_quit = 0;
	stream_ended = 0;
	underruns = 0;

	/* a good start before the voice asks for it */
	if (!Fill(RING_FRAMES / 2))
	{
		StreamClose();
		return 0;
	}

	if (sysThreadCreate(&thread_id, Thread, NULL, 900, 256 * 1024, THREAD_JOINABLE,
						(char *)"music_pack") != 0)
	{
		PS3_Log("[music] sysThreadCreate failed: %s as MIDI", name);
		StreamClose();
		return 0;
	}

	stream_open = 1;
	*rate = (int)st.rate;

	{
		char where[48];

		if (st.mem)
		{
			snprintf(where, sizeof(where), "%u KB in memory", (unsigned)(st.memlen / 1024));
		}
		else
		{
			snprintf(where, sizeof(where), "from the drive");
		}

		if (st.loop_end >= 0 || st.loop_start > 0)
		{
			PS3_Log("[music] %s -> %s (%s, %u Hz, %s, loop %lld-%lld)", name, path, kinds[st.kind], st.rate,
					where, st.loop_start, st.loop_end);
		}
		else
		{
			PS3_Log("[music] %s -> %s (%s, %u Hz, %s)", name, path, kinds[st.kind], st.rate, where);
		}
	}

	return 1;
}
