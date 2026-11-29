/*
 * detools as RTNode builds it: applying a sequential patch that carries no
 * compression of its own (RTNode's bundles compress the whole patch with xz),
 * through callbacks, with no file access.
 *
 * Include this, never ../src/detools.h: the library's structures depend on
 * these settings, and every file has to see the same ones.
 *
 * This file is RTNode's (GNU GPL v3); detools itself is in ../src under its
 * own licence (../LICENSE).
 */
#ifndef DETOOLS_RTNODE_H
#define DETOOLS_RTNODE_H

#define DETOOLS_CONFIG_FILE_IO                 0
#define DETOOLS_CONFIG_COMPRESSION_NONE        1
#define DETOOLS_CONFIG_COMPRESSION_LZMA        0
#define DETOOLS_CONFIG_COMPRESSION_CRLE        0
#define DETOOLS_CONFIG_COMPRESSION_HEATSHRINK  0

#include "../src/detools.h"

#endif
