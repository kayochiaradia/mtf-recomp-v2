// nn::fs results (module 2) the host's file systems return. Values from Atmosphère's fs_results.hpp (GPL-2, values
// only: docs/research/atmosphere-ro.md#licence). doc: docs/dev/reference/fs.md#results
#pragma once
#include "base/result.h"

#define R_FS_PATH_NOT_FOUND R_FS(1)
#define R_FS_PATH_ALREADY_EXISTS R_FS(2)
#define R_FS_TARGET_LOCKED R_FS(7)
#define R_FS_DIRECTORY_NOT_EMPTY R_FS(8)
#define R_FS_USABLE_SPACE_NOT_ENOUGH R_FS(30)   // nn::fs hands it back; past 1000 it would end the game (IsAbortNeeded)
#define R_FS_TARGET_NOT_FOUND R_FS(1002)
#define R_FS_OUT_OF_RANGE R_FS(3005)
#define R_FS_TOO_LONG_PATH R_FS(6003)
#define R_FS_INVALID_CHARACTER R_FS(6004)
#define R_FS_INVALID_PATH_FORMAT R_FS(6005)
#define R_FS_NOT_NORMALIZED R_FS(6007)
#define R_FS_INVALID_OFFSET R_FS(6061)
#define R_FS_INVALID_SIZE R_FS(6062)
#define R_FS_NULLPTR R_FS(6063)
#define R_FS_INVALID_OPEN_MODE R_FS(6072)
#define R_FS_INVALID_SAVE_DATA_SPACE_ID R_FS(6082)
#define R_FS_FILE_EXTENSION_WITHOUT_APPEND R_FS(6201)
#define R_FS_READ_NOT_PERMITTED R_FS(6202)
#define R_FS_WRITE_NOT_PERMITTED R_FS(6203)
#define R_FS_WRITE_MODE_FILE_NOT_CLOSED R_FS(6457)
