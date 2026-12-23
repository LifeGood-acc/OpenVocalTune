#pragma once
// Factory sounds as differences from the parameter defaults.
#include "Parameters.h"
#include <optional>

namespace ovt
{
struct FactoryPreset
{
    struct Setting { param::Index index; float value; };       // plain value

    const char* name;
    const char* category;
    std::vector<Setting> settings;

    std::optional<float> find (int index) const
    {
        for (auto& s : settings)
            if (s.index == index)
                return s.value;

        return {};
    }
};

const std::vector<FactoryPreset>& factoryPresets();
} // namespace ovt
