/*
 * ps3_musicpack.h -- music packs for EDuke32 and VoidSW on the PS3
 * (ps3_musicpack.c).
 */

#ifndef PS3_MUSICPACK_H
#define PS3_MUSICPACK_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 = a song found in a pack plays from it, 0 = always the MIDI: the
   "Music pack" of Sound > Music synth (Duke: cvar mus_ps3pack; Shadow
   Warrior: PS3MusicPack in its config). */
extern int32_t ps3_musicpack_on;

/* Looks up a MIDI file name ("grabbag.mid", "E1L01.MID") in the packs.
   When found (and the option is on): opens it, starts decoding and
   returns 1 with the song's sampling rate; the caller starts a voice with
   FX_StartDemandFeedPlayback(PS3_MusicPack_Feed, 16, 2, rate, ...).
   The previous song's voice must be stopped before (one stream). */
int  PS3_MusicPack_Open(const char *name, int *rate);

/* 1 if the option is on and a pack has that song. */
int  PS3_MusicPack_Has(const char *name);

/* The demand-feed callback: 16-bit little endian stereo, always a full
   block (silence while the decoder catches up). */
void PS3_MusicPack_Feed(const char **ptr, uint32_t *length, void *userdata);

/* Stops decoding and closes the file. Its voice must be stopped first. */
void PS3_MusicPack_Close(void);

/* The folders again (the option was turned on). */
void PS3_MusicPack_Rescan(void);

/* How many songs the packs have (0: no pack installed). */
int  PS3_MusicPack_Count(void);

/* How many .sf2 files USRDIR has (0: no SoundFont to choose). */
int  PS3_MusicPack_SoundFonts(void);

#ifdef __cplusplus
}
#endif

#endif
