#pragma once

#include <JuceHeader.h>
#include <vector>

// Song builder (0065, v2 in 0068): a song is a project document. Sections
// carry bar count, chord events, a melody/idea line, free multi-line lyrics
// and the takes recorded or imported for that section (one active take).
// The audio files live in the song's own folder (SongAudioStore); this store
// is pure message-thread metadata and is stored as one JSON array in the
// properties file under `songs`. Unit tested by Tests/test_SongStore.cpp.
//
// A song is still not a timeline: no per-bar audio regions, no mixer and no
// automation. Playback is a fixed-grid sequence of section takes.
struct SongChord
{
    int bar = 0;
    juce::String symbol, name;
};

struct SongTake
{
    juce::String id;          // unique within the song ("t1", "t2", ...)
    juce::String file;        // relative path under the song folder: takes/s1-t1.wav
    juce::String dryFile;     // optional companion DI path: takes/s1-t1-dry.wav (0069)
    int64_t lengthSamples = 0;
    double sampleRate = 0.0;
    int bars = 0;             // section bars at record time
    float recordedBpm = 0.0f; // 0 = unknown (older imports)
    int sourceSnippetId = 0;  // provenance only; 0 for recordings
    juce::Time createdAt;
};

struct SongSection
{
    juce::String id, name;
    int bars = 8;
    std::vector<SongChord> chords;
    juce::String idea;
    juce::String lyrics;         // free multi-line text (0067); \n breaks kept
    std::vector<SongTake> takes; // v2: recorded/imported performances
    juce::String activeTakeId;   // empty = no take selected
    int snippetId = 0;           // v1 legacy link, read-only; 0 for v2 links
    float recordedBpm = 0.0f;    // deprecated (v1 link metadata)
    int recordedBars = 0;
};

struct Song
{
    int version = 2;
    juce::String id, name;
    int keyRoot = 0;
    juce::String keyScale = "major";
    float bpm = 120.0f;
    int numerator = 4, denominator = 4;
    juce::String liveRigId;      // optional linked live rig id (0071)
    int defaultSceneIndex = 0;   // optional default scene (0..7)
    std::vector<SongSection> sections;
};

class SongStore
{
public:
    static constexpr int maxTakesPerSection = 8;

    void clear();

    const std::vector<Song>& all() const { return songs; }
    int size() const { return static_cast<int> (songs.size()); }
    const Song* find (const juce::String& id) const;

    // Sanitise every field and insert/replace by id. Returns false when the
    // name is blank or the store is full (64 songs).
    bool upsert (const Song& song);
    bool remove (const juce::String& id);

    // Look up by an id that has not been sanitised yet (the frontend sends
    // the document id verbatim).
    const Song* findSanitised (const juce::String& rawId) const;

    // Merge a frontend document save with what is already stored. Takes and
    // activeTakeId are backend-owned (capture/import/delete/select events),
    // so a stale document save can neither drop nor resurrect them. A stored
    // section missing from the incoming document is kept (an add/duplicate
    // save may still be in flight); an incoming section the store does not
    // know is new and its takes are stripped (audio only ever arrives through
    // a capture/import event). Pure: unit tested in Tests/test_SongStore.cpp.
    static Song mergeFrontendDocument (const Song& incoming, const Song* stored);

    // Clear legacy links whose snippet no longer exists (a deleted snippet or
    // a reloaded library folder). v2 takes are owned files and are not pruned
    // here. Returns true if anything changed.
    bool prune (const std::vector<int>& validSnippetIds);

    juce::String toJson() const;
    void fromJson (const juce::String& json);

private:
    std::vector<Song> songs;
};