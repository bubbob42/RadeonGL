/*
 * core31.h -- the core's minigl.library 31 calls (core31.c)
 */
#ifndef CORE_CORE31_H
#define CORE_CORE31_H

#include "core.h"
#include "gl31.h"

/* M1: texture parameters as floats and vectors, their queries, the palette's
 * sub-table and its queries. A query returns how many values went into v
 * (at most 4), 0 with the error said. */
void  Core31_TexParameterf(struct Core *c, ULONG target, ULONG pname, float param);
void  Core31_TexParameterfv(struct Core *c, ULONG target, ULONG pname, const float *params);
void  Core31_TexParameteriv(struct Core *c, ULONG target, ULONG pname, const LONG *params);
ULONG Core31_GetTexParameter(struct Core *c, ULONG target, ULONG pname, float *v);
void  Core31_ColorSubTable(struct Core *c, ULONG target, LONG start, LONG count, ULONG format,
                           ULONG type, const void *data);
void  Core31_GetColorTable(struct Core *c, ULONG target, ULONG format, ULONG type, void *table);
ULONG Core31_GetColorTableParameter(struct Core *c, ULONG target, ULONG pname, float *v);

#endif /* CORE_CORE31_H */
