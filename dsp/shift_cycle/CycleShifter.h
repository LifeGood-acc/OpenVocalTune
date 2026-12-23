#pragma once
// Pitch shifter that reads a delay line at the pitch ratio and jumps by whole periods (cycle repeat / cycle drop).
#include "../common/IPitchShifter.h"
#include <memory>

namespace ovt
{
std::unique_ptr<IPitchShifter> makeCycleShifter();
// Same engine with a nominal delay of 2.5 ms for every voice type and both quality settings ("Live").
std::unique_ptr<IPitchShifter> makeLiveShifter();
} // namespace ovt
