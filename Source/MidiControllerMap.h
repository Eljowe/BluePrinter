#pragma once

#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <vector>

// Universal MIDI footswitch mapping, Learn capture, and auto-consume filter
// (ticket 0070).
//
// Supports CC (momentary rising-edge >= 64 or latching), Program Change (PC),
// and Note-On (velocity > 0), always capturing the MIDI channel (1..16) so a
// footswitch on its own channel never collides with a MIDI keyboard in
// BluePrinter's merged standalone MIDI input stream.
//
// Threading:
//   - processMidiBuffer() runs on the audio thread with ZERO allocations and
//     ZERO blocking locks (uses tryEnter on the binding table + a preallocated
//     scratch MidiBuffer + a fixed lock-free SPSC trigger ring).
//   - Matched footswitch messages (and Learn captures) are stripped from the
//     buffer so synth chains never receive pedal traffic.
//   - All mutation, Learn commit, and JSON persistence run on the message
//     thread.
class MidiControllerMap
{
public:
    enum class MessageType : int
    {
        None = 0,
        CC = 1,
        ProgramChange = 2,
        NoteOn = 3
    };

    struct Binding
    {
        juce::String action;          // e.g. "scene:0", "scene:next", "song:next", "stomp:0"
        MessageType  type = MessageType::None;
        int          channel = 1;     // 1..16
        int          number = 0;      // CC / PC / Note 0..127
        bool         momentary = true;
    };

    struct LearnedMessage
    {
        MessageType type = MessageType::None;
        int         channel = 1;
        int         number = 0;
    };

    static constexpr int maxBindings = 32;
    static constexpr int triggerQueueCapacity = 32; // power of two

    // Message thread: configure bindings (rebuilds the audio-thread table).
    void setBinding (const Binding& binding);
    bool clearBinding (const juce::String& action);
    void clearAll();
    std::vector<Binding> getBindings() const;
    const Binding* findByAction (const juce::String& action) const;

    // Message thread: MIDI Learn lifecycle.
    void startLearn (const juce::String& action);
    void cancelLearn();
    bool isLearning() const { return learnArmed.load (std::memory_order_acquire); }
    juce::String getLearnAction() const;
    // Polled from timerCallback(): if the audio thread captured a message,
    // binds it to the armed action, returns true, and populates outBinding.
    bool consumeLearned (Binding& outBinding);

    // Audio thread: scans `midi`, strips matched footswitch messages (or the
    // first eligible message while Learn is armed) into `scratchOut` and swaps
    // back into `midi`. Pushes triggered binding indices into the lock-free
    // ring. Zero heap allocation when `scratchOut` is pre-ensured.
    void processMidiBuffer (juce::MidiBuffer& midi, juce::MidiBuffer& scratchOut);

    // Message thread: drain triggered action ids from the lock-free ring.
    bool popTriggeredAction (juce::String& outAction);

    // JSON serialisation (for PropertiesFile persistence & UI snapshot).
    juce::var toVar() const;
    juce::String toJson() const;
    void fromJson (const juce::String& json);

    static juce::String typeToString (MessageType type);
    static MessageType  stringToType (const juce::String& s);
    static juce::String formatBindingLabel (const Binding& b);

private:
    struct RtBinding
    {
        MessageType type = MessageType::None;
        uint8_t     channel = 1;
        uint8_t     number = 0;
        bool        momentary = true;
        bool        lastHigh = false; // audio-thread edge state for CC
    };

    void rebuildRtTable();
    void pushTriggeredIndex (int index) noexcept;

    mutable juce::CriticalSection lock;
    std::vector<Binding> bindings;
    juce::String learnAction;

    // Audio-thread table (copied under lock, read under tryEnter).
    std::array<RtBinding, maxBindings> rtBindings {};
    int rtCount = 0;

    // Lock-free Learn handoff: packed (type << 16) | (channel << 8) | number.
    std::atomic<bool>     learnArmed    { false };
    std::atomic<uint32_t> learnedPacked { 0 };

    // Lock-free SPSC ring of triggered binding indices.
    std::array<int, triggerQueueCapacity> triggerRing {};
    std::atomic<uint32_t> triggerWrite { 0 };
    std::atomic<uint32_t> triggerRead  { 0 };
};
