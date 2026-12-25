#include "MidiControllerMap.h"

#include <algorithm>

namespace
{
constexpr uint32_t packLearned (MidiControllerMap::MessageType type, int channel, int number) noexcept
{
    return (static_cast<uint32_t> (static_cast<int> (type)) << 16)
         | (static_cast<uint32_t> (channel & 0x1F) << 8)
         | static_cast<uint32_t> (number & 0x7F);
}
} // namespace

void MidiControllerMap::setBinding (const Binding& binding)
{
    if (binding.action.trim().isEmpty() || binding.type == MessageType::None)
        return;

    Binding clean = binding;
    clean.action = clean.action.trim().substring (0, 64);
    clean.channel = juce::jlimit (1, 16, clean.channel);
    clean.number = juce::jlimit (0, 127, clean.number);

    const juce::ScopedLock sl (lock);
    // Replace existing binding for the same action, and remove any duplicate
    // MIDI trigger on another action so one pedal maps cleanly to one action.
    bindings.erase (std::remove_if (bindings.begin(), bindings.end(),
                                    [&clean] (const Binding& b)
                                    {
                                        return b.action == clean.action
                                            || (b.type == clean.type
                                                && b.channel == clean.channel
                                                && b.number == clean.number);
                                    }),
                    bindings.end());

    if (static_cast<int> (bindings.size()) < maxBindings)
        bindings.push_back (clean);

    rebuildRtTable();
}

bool MidiControllerMap::clearBinding (const juce::String& action)
{
    const juce::ScopedLock sl (lock);
    const auto before = bindings.size();
    bindings.erase (std::remove_if (bindings.begin(), bindings.end(),
                                    [&action] (const Binding& b) { return b.action == action; }),
                    bindings.end());
    if (bindings.size() == before)
        return false;
    rebuildRtTable();
    return true;
}

void MidiControllerMap::clearAll()
{
    const juce::ScopedLock sl (lock);
    bindings.clear();
    rebuildRtTable();
}

std::vector<MidiControllerMap::Binding> MidiControllerMap::getBindings() const
{
    const juce::ScopedLock sl (lock);
    return bindings;
}

const MidiControllerMap::Binding* MidiControllerMap::findByAction (const juce::String& action) const
{
    const juce::ScopedLock sl (lock);
    for (const auto& b : bindings)
        if (b.action == action)
            return &b;
    return nullptr;
}

void MidiControllerMap::startLearn (const juce::String& action)
{
    if (action.trim().isEmpty())
        return;
    {
        const juce::ScopedLock sl (lock);
        learnAction = action.trim().substring (0, 64);
    }
    learnedPacked.store (0u, std::memory_order_release);
    learnArmed.store (true, std::memory_order_release);
}

void MidiControllerMap::cancelLearn()
{
    learnArmed.store (false, std::memory_order_release);
    learnedPacked.store (0u, std::memory_order_release);
    const juce::ScopedLock sl (lock);
    learnAction.clear();
}

juce::String MidiControllerMap::getLearnAction() const
{
    const juce::ScopedLock sl (lock);
    return learnArmed.load (std::memory_order_acquire) ? learnAction : juce::String();
}

bool MidiControllerMap::consumeLearned (Binding& outBinding)
{
    const uint32_t packed = learnedPacked.exchange (0u, std::memory_order_acq_rel);
    if (packed == 0u)
        return false;

    juce::String targetAction;
    {
        const juce::ScopedLock sl (lock);
        targetAction = learnAction;
        learnAction.clear();
    }
    if (targetAction.isEmpty())
        return false;

    Binding b;
    b.action = targetAction;
    b.type = static_cast<MessageType> ((packed >> 16) & 0xFFu);
    b.channel = static_cast<int> ((packed >> 8) & 0x1Fu);
    b.number = static_cast<int> (packed & 0x7Fu);
    b.momentary = true;
    setBinding (b);
    outBinding = b;
    return true;
}

void MidiControllerMap::rebuildRtTable()
{
    rtCount = static_cast<int> (juce::jmin<size_t> (bindings.size(), static_cast<size_t> (maxBindings)));
    for (int i = 0; i < rtCount; ++i)
    {
        rtBindings[static_cast<size_t> (i)].type = bindings[static_cast<size_t> (i)].type;
        rtBindings[static_cast<size_t> (i)].channel = static_cast<uint8_t> (bindings[static_cast<size_t> (i)].channel);
        rtBindings[static_cast<size_t> (i)].number = static_cast<uint8_t> (bindings[static_cast<size_t> (i)].number);
        rtBindings[static_cast<size_t> (i)].momentary = bindings[static_cast<size_t> (i)].momentary;
        rtBindings[static_cast<size_t> (i)].lastHigh = false;
    }
}

void MidiControllerMap::pushTriggeredIndex (int index) noexcept
{
    const uint32_t w = triggerWrite.load (std::memory_order_relaxed);
    const uint32_t r = triggerRead.load (std::memory_order_acquire);
    if (w - r >= static_cast<uint32_t> (triggerQueueCapacity))
        return;
    triggerRing[w & static_cast<uint32_t> (triggerQueueCapacity - 1)] = index;
    triggerWrite.store (w + 1, std::memory_order_release);
}

void MidiControllerMap::processMidiBuffer (juce::MidiBuffer& midi, juce::MidiBuffer& scratchOut)
{
    if (midi.isEmpty())
        return;

    const bool learning = learnArmed.load (std::memory_order_acquire);
    const bool gotLock = lock.tryEnter();
    const int count = gotLock ? rtCount : 0;

    if (! learning && count == 0)
    {
        if (gotLock)
            lock.exit();
        return;
    }

    scratchOut.clear();
    bool anyConsumed = false;
    bool learnedThisBlock = false;

    for (const auto metadata : midi)
    {
        const auto msg = metadata.getMessage();
        bool consumed = false;

        if (learning && ! learnedThisBlock)
        {
            MessageType capType = MessageType::None;
            int capCh = msg.getChannel();
            int capNum = 0;
            if (msg.isController() && msg.getControllerValue() >= 64)
            {
                capType = MessageType::CC;
                capNum = msg.getControllerNumber();
            }
            else if (msg.isProgramChange())
            {
                capType = MessageType::ProgramChange;
                capNum = msg.getProgramChangeNumber();
            }
            else if (msg.isNoteOn() && msg.getVelocity() > 0)
            {
                capType = MessageType::NoteOn;
                capNum = msg.getNoteNumber();
            }

            if (capType != MessageType::None && capCh >= 1 && capCh <= 16)
            {
                learnedPacked.store (packLearned (capType, capCh, capNum), std::memory_order_release);
                learnArmed.store (false, std::memory_order_release);
                learnedThisBlock = true;
                consumed = true;
            }
        }
        else if (count > 0)
        {
            const int ch = msg.getChannel();
            for (int i = 0; i < count; ++i)
            {
                auto& b = rtBindings[static_cast<size_t> (i)];
                if (b.channel != ch)
                    continue;

                if (b.type == MessageType::CC && msg.isController()
                    && msg.getControllerNumber() == b.number)
                {
                    consumed = true;
                    const bool high = msg.getControllerValue() >= 64;
                    if (b.momentary)
                    {
                        if (high && ! b.lastHigh)
                            pushTriggeredIndex (i);
                    }
                    else
                    {
                        if (high != b.lastHigh)
                            pushTriggeredIndex (i);
                    }
                    b.lastHigh = high;
                    break;
                }

                if (b.type == MessageType::ProgramChange && msg.isProgramChange()
                    && msg.getProgramChangeNumber() == b.number)
                {
                    consumed = true;
                    pushTriggeredIndex (i);
                    break;
                }

                if (b.type == MessageType::NoteOn
                    && (msg.isNoteOn() || msg.isNoteOff())
                    && msg.getNoteNumber() == b.number)
                {
                    consumed = true;
                    if (msg.isNoteOn() && msg.getVelocity() > 0)
                        pushTriggeredIndex (i);
                    break;
                }
            }
        }

        if (consumed)
            anyConsumed = true;
        else
            scratchOut.addEvent (metadata.data, metadata.numBytes, metadata.samplePosition);
    }

    if (gotLock)
        lock.exit();

    if (anyConsumed)
        midi.swapWith (scratchOut);
}

bool MidiControllerMap::popTriggeredAction (juce::String& outAction)
{
    const uint32_t r = triggerRead.load (std::memory_order_relaxed);
    const uint32_t w = triggerWrite.load (std::memory_order_acquire);
    if (r == w)
        return false;

    const int index = triggerRing[r & static_cast<uint32_t> (triggerQueueCapacity - 1)];
    triggerRead.store (r + 1, std::memory_order_release);

    const juce::ScopedLock sl (lock);
    if (index < 0 || index >= static_cast<int> (bindings.size()))
        return false;
    outAction = bindings[static_cast<size_t> (index)].action;
    return true;
}

juce::String MidiControllerMap::typeToString (MessageType type)
{
    switch (type)
    {
        case MessageType::CC:            return "cc";
        case MessageType::ProgramChange: return "pc";
        case MessageType::NoteOn:        return "note";
        default:                         return "";
    }
}

MidiControllerMap::MessageType MidiControllerMap::stringToType (const juce::String& s)
{
    if (s == "cc")   return MessageType::CC;
    if (s == "pc")   return MessageType::ProgramChange;
    if (s == "note") return MessageType::NoteOn;
    return MessageType::None;
}

juce::String MidiControllerMap::formatBindingLabel (const Binding& b)
{
    if (b.type == MessageType::None)
        return {};
    const auto prefix = "Ch" + juce::String (b.channel) + " ";
    if (b.type == MessageType::CC)
        return prefix + "CC" + juce::String (b.number);
    if (b.type == MessageType::ProgramChange)
        return prefix + "PC" + juce::String (b.number);
    return prefix + "Note " + juce::String (b.number);
}

juce::var MidiControllerMap::toVar() const
{
    const juce::ScopedLock sl (lock);
    juce::Array<juce::var> arr;
    for (const auto& b : bindings)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("action", b.action);
        obj->setProperty ("type", typeToString (b.type));
        obj->setProperty ("channel", b.channel);
        obj->setProperty ("number", b.number);
        obj->setProperty ("momentary", b.momentary);
        obj->setProperty ("label", formatBindingLabel (b));
        arr.add (juce::var (obj));
    }
    return juce::var (arr);
}

juce::String MidiControllerMap::toJson() const
{
    return juce::JSON::toString (toVar());
}

void MidiControllerMap::fromJson (const juce::String& json)
{
    clearAll();
    const auto parsed = juce::JSON::parse (json);
    const auto* arr = parsed.getArray();
    if (arr == nullptr)
        return;

    for (const auto& item : *arr)
    {
        const auto* obj = item.getDynamicObject();
        if (obj == nullptr)
            continue;
        Binding b;
        b.action = obj->getProperty ("action").toString().trim();
        b.type = stringToType (obj->getProperty ("type").toString());
        b.channel = static_cast<int> (obj->getProperty ("channel"));
        b.number = static_cast<int> (obj->getProperty ("number"));
        const auto mom = obj->getProperty ("momentary");
        b.momentary = mom.isVoid() ? true : static_cast<bool> (mom);
        setBinding (b);
    }
}
