#pragma once
// Race arm C: f0-informed spectral pitch shifter. See SpectralShifter.cpp for the method.
#include "../common/IPitchShifter.h"
#include <memory>

namespace ovt
{
std::unique_ptr<IPitchShifter> makeSpectralShifter();
} // namespace ovt
