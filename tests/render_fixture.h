/* SPDX-License-Identifier: MPL-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define INTEL_FIXTURE_NAME "IntelRcsProbe.card"
#define INTEL_FIXTURE_ID 0x4b424c31UL
#define INTEL_BCS_FIXTURE_ID 0x4b424c32UL

enum IntelFixtureRequest { INTEL_TEST_DRAW, INTEL_TEST_RELEASE, INTEL_TEST_BLIT, INTEL_TEST_PROGRAM, INTEL_TEST_SWAPPED_PROGRAM, INTEL_TEST_UNIFORM_SPLIT
};

enum IntelFixtureStep {
    INTEL_FIXTURE_ABSENT, INTEL_FIXTURE_BUSY, INTEL_FIXTURE_OWNER, INTEL_FIXTURE_ALLOC,
    INTEL_FIXTURE_COPY, INTEL_FIXTURE_QUEUE, INTEL_FIXTURE_CACHE, INTEL_FIXTURE_CONTEXT,
    INTEL_FIXTURE_BLUE, INTEL_FIXTURE_RED, INTEL_FIXTURE_COMPLETE, INTEL_FIXTURE_RELEASED,
    INTEL_FIXTURE_RGB565, INTEL_FIXTURE_BGRA, INTEL_FIXTURE_BCS, INTEL_FIXTURE_DIRECT, INTEL_FIXTURE_OVERLAP,
    INTEL_FIXTURE_PROGRAM_FORMAT
};

struct IntelFixtureReport {
    uint32_t id, step, retained, sequence, mocs, checked, wrong, blue, red, edge;
};

struct IntelFixture;
struct IntelGraphics;
struct IntelScanout;
struct BoardInfo;

void runIntelFixture(struct IntelFixture** pending, struct IntelGraphics* hardware,
    const struct IntelScanout* scanout, struct BoardInfo* board, uint32_t offset,
    uint32_t pitch, uint32_t request, struct IntelFixtureReport* report, const uint8_t* bundle, uint32_t bundle_bytes);

bool checkIntelFixturePixels(const volatile uint32_t* page, bool triangle, struct IntelFixtureReport* report);
