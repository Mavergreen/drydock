/* write_inputs.h -- the schema-1 JSON shipyard's mavericks-xcode-inputs (xcode-project-inputs.m) writes. */

#ifndef DRYDOCK_XCODE_WRITE_INPUTS_H
#define DRYDOCK_XCODE_WRITE_INPUTS_H

#include <stdio.h>

#include "pbxproj.h"

/* The targets in the order Foundation's -[NSString compare:] sorts their names: by code point once each name is
 * canonically decomposed (É is E and U+0301, so it sorts before Ea; ß and Ø stay whole and sort past ~), as
 * nsorder.h does it: 0 with order[0..xp_count) filled, or 1 with why when two or more targets are to be sorted and a
 * name holds a character nsorder does not know or two combining marks in a row (where Unicode reorders them), or
 * two names are canonically equivalent (compare: calls them equal). */
int inputs_order(const XProject *, size_t *order, char *why, size_t whysz);

/* Writes {"schema":1,"targets":{NAME:{"headers":[...],"resources":[...],"sources":[...]}}}, one target and one entry
 * {"kind","path"[,"type"]} per line, strings quoted as the .m quotes them. 0; -1 on a write error; -2 out of memory;
 * -3 when inputs_order refuses, and -4 when the output would pass xp_output_cap(), each with why. */
int write_inputs(const XProject *, FILE *out, char *why, size_t whysz);

#endif
