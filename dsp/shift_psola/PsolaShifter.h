#pragma once
// Pitch-synchronous overlap-add shifter (arm A). See PsolaShifter.cpp for the method.
#include "../common/IPitchShifter.h"
#include <memory>

namespace ovt
{
std::unique_ptr<IPitchShifter> makePsolaShifter();
} // namespace ovt
