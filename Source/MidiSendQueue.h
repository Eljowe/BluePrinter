#pragma once

#include <JuceHeader.h>
#include <atomic>
#include <cstdint>

// Lock-free hand-off for direct MIDI output (clock + Start/Stop).
//
// The audio thread used to call MidiOutput::sendMessageNow() straight from
// processBlock, which took the output device's lock and blocked on the
// driver. This queue replaces that path: processBlock only enqueues a POD
// event (no lock, no allocation, no driver call) and MidiClockOutput's
// sender thread drains it and does the actual sends.
//
// Two channels, deliberately separate:
//   - Clock pulses (0xF8) go through a fixed-size SPSC ring and are dropped
//     when it is full: a missed pulse is a tiny timing wobble, and the ring
//     is huge compared with what the sender drains.
//   - Start/Stop go through a one-slot atomic mailbox, so a full pulse ring
//     can never drop a transport command. A later command overwrites an
//     earlier one: Start immediately followed by Stop collapses to Stop,
//     which is the correct net state for the receiver.
//
// The sender applies one ordering rule on top (transportFlushesPulses): when
// the popped command is Stop, the queued pulse train is discarded before the
// Stop is sent, so the receiver never keeps stepping after it stopped.
//
// Pure and allocation-free, unit-tested in Tests/test_MidiSendQueue.cpp.
class MidiSendQueue
{
public:
    // One raw MIDI message. POD, so queuing one never allocates.
    struct Event
    {
        uint8_t data[3] { 0, 0, 0 };
        uint8_t size = 0;
    };

    // Ring capacity in events. Must be a power of two (the index wrap is a
    // mask). 1024 events is ~40 s of clock at 24 ppqn; the sender drains it
    // every millisecond in practice.
    static constexpr int capacity = 1024;

    // Producer side (audio thread). Returns false when the ring is full;
    // the pulse is dropped rather than blocking.
    bool push (const Event& event) noexcept
    {
        const auto write = writeIndex.load (std::memory_order_relaxed);
        const auto read  = readIndex.load (std::memory_order_acquire);

        if (write - read >= static_cast<uint32_t> (capacity))
            return false;

        events[write & indexMask] = event;
        writeIndex.store (write + 1, std::memory_order_release);
        return true;
    }

    // Consumer side (the sender thread). Returns false when empty.
    bool pop (Event& out) noexcept
    {
        const auto read  = readIndex.load (std::memory_order_relaxed);
        const auto write = writeIndex.load (std::memory_order_acquire);

        if (read == write)
            return false;

        out = events[read & indexMask];
        readIndex.store (read + 1, std::memory_order_release);
        return true;
    }

    bool isEmpty() const noexcept
    {
        return readIndex.load (std::memory_order_acquire)
            == writeIndex.load (std::memory_order_acquire);
    }

    int getNumQueued() const noexcept
    {
        const auto write = writeIndex.load (std::memory_order_acquire);
        const auto read  = readIndex.load (std::memory_order_acquire);
        return static_cast<int> (write - read);
    }

    // Start/Stop mailbox. `Event::size` must be 1: transport messages are
    // always a single status byte, and status bytes are >= 0x80, so 0 is a
    // safe "nothing pending" sentinel.
    void pushTransport (const Event& event) noexcept
    {
        jassert (event.size == 1);
        transportStatus.store (event.data[0], std::memory_order_release);
    }

    // Pops the pending transport command, if any. At most one per call.
    bool popTransport (Event& out) noexcept
    {
        const auto status = transportStatus.exchange (0, std::memory_order_acq_rel);
        if (status == 0)
            return false;

        out = Event { { status, 0, 0 }, 1 };
        return true;
    }

    // True while a transport command is waiting. Lets the sender finish its
    // pulse batch early: the command (popped at the top of the next pass) must
    // not be overtaken by pulses.
    bool hasPendingTransport() const noexcept
    {
        return transportStatus.load (std::memory_order_acquire) != 0;
    }

    // One-slot lock-free Program Change mailbox (0070) for hardware drum
    // machine pattern switching. Packed as (1 << 16) | (status << 8) | program.
    void pushProgramChange (int channel1Based, int program0To127) noexcept
    {
        const uint8_t ch = static_cast<uint8_t> (juce::jlimit (1, 16, channel1Based) - 1);
        const uint8_t status = static_cast<uint8_t> (0xC0u | ch);
        const uint8_t prog = static_cast<uint8_t> (juce::jlimit (0, 127, program0To127));
        const uint32_t packed = (1u << 16) | (static_cast<uint32_t> (status) << 8) | prog;
        programChangePacked.store (packed, std::memory_order_release);
    }

    bool popProgramChange (Event& out) noexcept
    {
        const uint32_t packed = programChangePacked.exchange (0u, std::memory_order_acq_rel);
        if (packed == 0u)
            return false;

        out = Event { { static_cast<uint8_t> ((packed >> 8) & 0xFFu),
                        static_cast<uint8_t> (packed & 0x7Fu), 0 }, 2 };
        return true;
    }

    // Lock-free SPSC ring for outbound Note-On / Note-Off messages (0074)
    // emitted by StepSequencer lanes targeting external MIDI hardware.
    static constexpr int noteCapacity = 256;

    bool pushNote (uint8_t status, uint8_t note, uint8_t velocity) noexcept
    {
        const auto write = noteWriteIndex.load (std::memory_order_relaxed);
        const auto read  = noteReadIndex.load (std::memory_order_acquire);
        if (write - read >= static_cast<uint32_t> (noteCapacity))
            return false;

        noteEvents[write & noteIndexMask] = Event { { status,
                                                      static_cast<uint8_t> (note & 0x7Fu),
                                                      static_cast<uint8_t> (velocity & 0x7Fu) }, 3 };
        noteWriteIndex.store (write + 1, std::memory_order_release);
        return true;
    }

    bool popNote (Event& out) noexcept
    {
        const auto read  = noteReadIndex.load (std::memory_order_relaxed);
        const auto write = noteWriteIndex.load (std::memory_order_acquire);
        if (read == write)
            return false;

        out = noteEvents[read & noteIndexMask];
        noteReadIndex.store (read + 1, std::memory_order_release);
        return true;
    }

    // MIDI Stop status byte.
    static constexpr uint8_t midiStopStatus = 0xFC;

    // Sender-side ordering rule for a popped transport command: a Stop must
    // be the last message the receiver hears, so the queued pulse train is
    // discarded before it is sent (otherwise gear keeps stepping after the
    // user stopped the clock). A Start is sent first and the queued pulses
    // follow it, which is the correct order for a running train.
    static constexpr bool transportFlushesPulses (uint8_t statusByte) noexcept
    {
        return statusByte == midiStopStatus;
    }

    // Consumer side only (the sender thread): drop every queued pulse.
    // Returns how many were discarded. Used for the Stop rule above.
    int clearPulses() noexcept
    {
        int dropped = 0;
        Event event;
        while (pop (event))
            ++dropped;
        return dropped;
    }

private:
    static constexpr uint32_t indexMask     = static_cast<uint32_t> (capacity - 1);
    static constexpr uint32_t noteIndexMask = static_cast<uint32_t> (noteCapacity - 1);

    Event events[capacity] {};
    std::atomic<uint32_t> writeIndex { 0 };
    std::atomic<uint32_t> readIndex  { 0 };
    std::atomic<uint8_t>  transportStatus { 0 };
    std::atomic<uint32_t> programChangePacked { 0 };

    Event noteEvents[noteCapacity] {};
    std::atomic<uint32_t> noteWriteIndex { 0 };
    std::atomic<uint32_t> noteReadIndex  { 0 };
};
