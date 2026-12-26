#pragma once

#include <JuceHeader.h>
#include <vector>

// Live Rig, Scene, and Stompbox data model + folder persistence (ticket 0070).
//
// A Live Rig is a full multi-chain performance bundle saved under
// `%APPDATA%/Retrokielto/live-rigs/<id>.json`:
//   - `chainsState`: full multi-chain JSON (reusing ChainStatePersistence)
//   - `scenes`: up to 8 instant, zero-reload performance snapshots
//   - `stompboxes`: up to 8 independent chain/slot toggle switches
//
// Pure message-thread storage; unit-tested in Tests/test_LiveRig.cpp.

struct LiveChainOverride
{
    juce::String chainId;
    bool         inputMuted = false; // smooth spillover input mute (trails)
    bool         hardMuted = false;  // hard output mute (optional CPU/cut)
    float        volumeDb = 0.0f;    // -60..+12 dB
    bool         wantsMidi = true;
    std::vector<bool> slotBypasses;
};

struct LiveScene
{
    juce::String name;
    std::vector<LiveChainOverride> chains;
    float        bpm = 0.0f;           // <= 0 means keep current BPM
    juce::String clockAction = "keep"; // "keep" | "start" | "stop"
    int          drumPcChannel = 1;    // 1..16
    int          drumPcProgram = -1;   // -1 = none, 0..127 = send PC
};

struct LiveStompbox
{
    juce::String label;
    juce::String target = "chainInput"; // "chainInput" | "chainMute" | "slotBypass"
    juce::String chainId;
    int          slotIndex = 0;
};

struct LiveRigDocument
{
    static constexpr int currentVersion = 1;
    static constexpr int maxScenes = 8;
    static constexpr int maxStompboxes = 8;

    int          version = currentVersion;
    juce::String id;
    juce::String name;
    juce::var    chainsState;
    std::vector<LiveScene>    scenes;
    std::vector<LiveStompbox> stompboxes;
    // Rich metadata (Jam Sets parity). All optional on disk: rigs saved
    // before these fields existed load with "" / false defaults.
    juce::String color;           // 8-colour palette key or ""
    juce::String tags;            // comma-separated
    juce::String comments;
    bool         favourite = false;
    juce::String updatedAt;       // ISO-8601; stamped on every save/meta update
};

struct LiveRigSummary
{
    juce::String id;
    juce::String name;
    int          sceneCount = 0;
    int          stompboxCount = 0;
    juce::String color;
    juce::String tags;
    juce::String comments;
    bool         favourite = false;
    juce::String updatedAt;       // ISO-8601, falling back to the file mtime
};

class LiveRigStore
{
public:
    explicit LiveRigStore (juce::File rootFolder = {});

    juce::File getRootFolder() const { return root; }
    juce::File resolveRigFile (const juce::String& id) const;

    std::vector<LiveRigSummary> listRigs() const;
    bool saveRig (const LiveRigDocument& rig, juce::String& outId, juce::String& outError) const;
    // Updates metadata only (name/colour/tags/comments/favourite), preserving
    // chainsState/scenes/stompboxes and any other stored properties.
    bool updateRigMeta (const juce::String& id, const juce::String& name,
                        const juce::String& color, const juce::String& tags,
                        const juce::String& comments, bool favourite,
                        juce::String& outError) const;
    bool loadRig (const juce::String& id, LiveRigDocument& outRig, juce::String& outError) const;
    bool deleteRig (const juce::String& id) const;

    static LiveRigDocument sanitise (const LiveRigDocument& input);
    static juce::var  toVar (const LiveRigDocument& rig);
    static bool       fromVar (const juce::var& v, LiveRigDocument& outRig);
    static juce::var  sceneToVar (const LiveScene& scene);
    static LiveScene  sceneFromVar (const juce::var& v);
    static juce::var  stompboxToVar (const LiveStompbox& stomp);
    static LiveStompbox stompboxFromVar (const juce::var& v);
    static juce::String sanitiseId (const juce::String& raw, int maxChars = 48);

private:
    juce::File root;
};
