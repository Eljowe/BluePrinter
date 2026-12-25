#include "TestRunner.h"
#include "MidiControllerMap.h"

BP_TEST (MidiControllerMap_matchesConsumesAndRespectsChannel)
{
    MidiControllerMap map;
    map.setBinding ({ "scene:0", MidiControllerMap::MessageType::CC, 16, 20, true });
    map.setBinding ({ "scene:1", MidiControllerMap::MessageType::ProgramChange, 16, 3, true });
    map.setBinding ({ "stomp:0", MidiControllerMap::MessageType::NoteOn, 16, 36, true });

    juce::MidiBuffer midi;
    juce::MidiBuffer scratch;
    // Footswitch CC 20 on Ch 16 -> should trigger and be stripped.
    midi.addEvent (juce::MidiMessage::controllerEvent (16, 20, 127), 0);
    // Keyboard Note-On on Ch 1 -> must NOT be consumed.
    midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 1);
    // Footswitch PC 3 on Ch 16 -> should trigger and be stripped.
    midi.addEvent (juce::MidiMessage::programChange (16, 3), 2);
    // Footswitch Note 36 on Ch 16 -> should trigger and be stripped.
    midi.addEvent (juce::MidiMessage::noteOn (16, 36, (juce::uint8) 127), 3);

    map.processMidiBuffer (midi, scratch);

    // Only the Ch 1 keyboard note should remain in `midi`.
    int remaining = 0;
    for (const auto m : midi)
    {
        ++remaining;
        BP_CHECK_EQ (m.getMessage().getChannel(), 1);
        BP_CHECK_EQ (m.getMessage().getNoteNumber(), 60);
    }
    BP_CHECK_EQ (remaining, 1);

    juce::String act;
    BP_CHECK (map.popTriggeredAction (act));
    BP_CHECK_EQ (act, juce::String ("scene:0"));
    BP_CHECK (map.popTriggeredAction (act));
    BP_CHECK_EQ (act, juce::String ("scene:1"));
    BP_CHECK (map.popTriggeredAction (act));
    BP_CHECK_EQ (act, juce::String ("stomp:0"));
    BP_CHECK (! map.popTriggeredAction (act));

    // Momentary CC stays high -> second 127 does not retrigger until it drops < 64.
    midi.clear();
    midi.addEvent (juce::MidiMessage::controllerEvent (16, 20, 127), 0);
    map.processMidiBuffer (midi, scratch);
    BP_CHECK (! map.popTriggeredAction (act));

    midi.clear();
    midi.addEvent (juce::MidiMessage::controllerEvent (16, 20, 0), 0);
    midi.addEvent (juce::MidiMessage::controllerEvent (16, 20, 127), 1);
    map.processMidiBuffer (midi, scratch);
    BP_CHECK (map.popTriggeredAction (act));
    BP_CHECK_EQ (act, juce::String ("scene:0"));
}

BP_TEST (MidiControllerMap_learnCapturesStripsAndRoundTripsJson)
{
    MidiControllerMap map;
    map.startLearn ("scene:next");
    BP_CHECK (map.isLearning());

    juce::MidiBuffer midi;
    juce::MidiBuffer scratch;
    midi.addEvent (juce::MidiMessage::programChange (10, 7), 0);
    midi.addEvent (juce::MidiMessage::noteOn (1, 64, (juce::uint8) 90), 1);

    map.processMidiBuffer (midi, scratch);
    BP_CHECK (! map.isLearning());

    // Learned PC was consumed; Ch 1 note survived.
    int remaining = 0;
    for (const auto m : midi)
    {
        ++remaining;
        BP_CHECK_EQ (m.getMessage().getChannel(), 1);
    }
    BP_CHECK_EQ (remaining, 1);

    MidiControllerMap::Binding learned;
    BP_CHECK (map.consumeLearned (learned));
    BP_CHECK_EQ (learned.action, juce::String ("scene:next"));
    BP_CHECK_EQ (static_cast<int> (learned.type), static_cast<int> (MidiControllerMap::MessageType::ProgramChange));
    BP_CHECK_EQ (learned.channel, 10);
    BP_CHECK_EQ (learned.number, 7);

    // JSON round-trip.
    const auto json = map.toJson();
    MidiControllerMap restored;
    restored.fromJson (json);
    const auto* b = restored.findByAction ("scene:next");
    BP_CHECK (b != nullptr);
    if (b != nullptr)
    {
        BP_CHECK_EQ (b->channel, 10);
        BP_CHECK_EQ (b->number, 7);
    }
}
