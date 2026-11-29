//
// Mockingboard support
//
// by James Hammons
// (C) 2018 Underground Software
//

#ifndef __MOCKINGBOARD_H__
#define __MOCKINGBOARD_H__

#include <stdint.h>
#include <stdio.h>
#include "v6522via.h"
#include "vay8910.h"

struct MOCKINGBOARD
{
	V6522VIA via[2];
	VAY_3_8910 ay[2];
};

// Up to two Mockingboards max should be installed
#define MB_MAX_BOARDS 2

// Exported variables
extern MOCKINGBOARD mb[MB_MAX_BOARDS];

// Exported functions
void MBReset(void);
//void MBWrite(int chipNum, uint8_t reg, uint8_t byte);
//uint8_t MBRead(int chipNum, uint8_t reg);
void MBRun(uint16_t cycles);
bool MBIsActive(void);
bool MBSaveState(FILE *);
bool MBLoadState(FILE *);
void MBRecomputeIRQ(void);
//void InstallMockingboard(uint8_t slot);

void MBGetSamples(int32_t * left, int32_t * right);
bool MBInstalled(void);
void InstallMockingboard(uint8_t slot, int board);

#endif	// __MOCKINGBOARD_H__
