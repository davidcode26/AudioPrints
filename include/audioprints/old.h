#pragma once
/*
 * The two older kinds of print (print.h with tones.h and rough.h; peaks.h) are deprecated: the third kind, slices.h, is the one
 * that is worked on. Their code stays as it is and goes on working, and every function of theirs is marked, so a compiler says
 * so where one is called. Whoever still means to use them says so before the first of those headers, or to the compiler:
 *
 *     #define AUDIOPRINTS_OLD_PRINTS
 *
 * and nothing is said.
 */
#ifndef AUDIOPRINTS_OLD
#if !defined(AUDIOPRINTS_OLD_PRINTS) && (defined(__GNUC__) || defined(__clang__))
#define AUDIOPRINTS_OLD __attribute__((deprecated("an older kind of print: use audioprints/slices.h, or define AUDIOPRINTS_OLD_PRINTS")))
#else
#define AUDIOPRINTS_OLD
#endif
#endif
