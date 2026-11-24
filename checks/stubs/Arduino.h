// Stub mínimo do Arduino para compilar no PC os headers/arquivos dos firmwares
// (TT&C: common/obc_frames.h; ADCS: obc_link.cpp). Só o que esses arquivos usam.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#ifndef PI
#define PI 3.14159265358979f
#endif
#define A0 14
#define A1 15
#define A2 16
#define A3 17
#define A4 18
#define A5 19
#define A6 20
#define A7 21
#define F(x) (x)
