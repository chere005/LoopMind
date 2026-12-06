#include "FxStackJson.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace FxJson
{
juce::var slotToVar (const FxSlotConfig& slot)
{
    const auto& spec = fxTypeInfo (slot.type);
    auto* object = new juce::DynamicObject();
    object->setProperty ("type", spec.id);
    object->setProperty ("bypass", slot.bypassed);
    object->setProperty ("mix", slot.mix);
    juce::Array<juce::var> values;
    for (int parameter = 0; parameter < spec.numParameters; ++parameter)
        values.add (slot.values[(size_t) parameter]);
    object->setProperty ("values", values);
    return juce::var (object);
}

juce::var stackToVar (const FxStackConfig& stack)
{
    juce::Array<juce::var> effects;
    for (const auto& slot : stack)
        effects.add (slotToVar (slot));
    return juce::var (effects);
}

float clampedNumber (const juce::var& value, float fallback, float minimum, float maximum)
{
    if (! value.isInt() && ! value.isInt64() && ! value.isDouble())
        return fallback;
    const auto numeric = (double) value;
    return std::isfinite (numeric) ? (float) std::clamp (numeric, (double) minimum, (double) maximum) : fallback;
}

FxStackConfig stackFromVar (const juce::var& value)
{
    FxStackConfig stack;
    if (const auto* effects = value.getArray())
        for (const auto& effect : *effects)
        {
            const auto type = fxTypeFromId (effect.getProperty ("type", "").toString().toStdString());
            if (! type || stack.size() >= kMaxFxSlots)
                continue;
            auto slot = defaultFxSlot (*type);
            const auto& spec = fxTypeInfo (*type);
            slot.bypassed = (bool) effect.getProperty ("bypass", false);
            slot.mix = clampedNumber (effect.getProperty ("mix", {}), slot.mix, 0.0f, 1.0f);
            const auto parameterValues = effect.getProperty ("values", {});
            if (const auto* values = parameterValues.getArray())
                for (int i = 0; i < spec.numParameters && i < values->size(); ++i)
                {
                    const auto& parameter = spec.parameters[(size_t) i];
                    auto& setting = slot.values[(size_t) i];
                    setting = clampedNumber (values->getReference (i), setting, parameter.minimum, parameter.maximum);
                }
            stack.push_back (slot);
        }
    return stack;
}
} // namespace FxJson
} // namespace lm
