/*
 * layoutpad.c -- bytes that keep the code hunk's size where GLQuake measured
 * it fast (2026-12-06, the 0.61 candidate)
 *
 * The 68060 measures where code and data land, not only what runs: 0.60 +
 * tcl-flush ran GLQuake 0.42 % faster than 0.60, hang-alpha alone +0.06 %,
 * both together +0.30 % (0.72 % behind tcl-flush; ab_4way.sh, six pads).
 * The code hunks: 0.60 289,408 bytes (640 mod 2048), tcl-flush 289,552
 * (784), the candidate 289,712 (944). This pad, linked behind everything
 * (Makefile CORE_FINAL), brings the candidate's hunk to tcl-flush's size
 * modulo 2048. Nothing reads it.
 */

#include "core.h"

const char Core_LayoutPad[1888] = "layout pad (layoutpad.c)";
