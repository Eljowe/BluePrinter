#pragma once

#include <JuceHeader.h>
#include <cstdint>
#include <memory>
#include <vector>

#include "SongStore.h"

// Message-thread audio storage for song takes (0068). Each song owns a
// folder under <appData>/Retrokielto/Songs/<songId>/takes; takes are 24-bit
// WAVs referenced by a relative path in the song document. The store never
// runs on the audio thread: recording finalisation writes here, and playback
// preloads from here.
//
// Path safety: every resolved file must be a child of the song folder
// (juce::File::isAChildOf). Absolute paths, traversal and foreign separators
// are rejected before any read/write/delete.
class SongAudioStore
{
public:
    explicit SongAudioStore (juce::File rootFolder = {});

    juce::File getRootFolder() const;
    juce::File getSongFolder (const juce::String& songId) const;
    juce::File getTakesFolder (const juce::String& songId) const;

    // Resolves a relative take file under the song folder. Returns an invalid
    // File when the id/path is unsafe.
    juce::File resolveTakeFile (const juce::String& songId,
                                const juce::String& relativeFile) const;

    bool ensureSongFolder (const juce::String& songId, juce::String& outError) const;

    // Writes `audio` as 24-bit WAV and returns its relative path
    // ("takes/<sectionId>-<takeId>.wav"). The write goes to a temporary
    // file beside the target which is then renamed into place, so a failed
    // write leaves no partial final file and never deletes the previous take.
    bool writeTake (const juce::String& songId,
                    const juce::String& sectionId,
                    const juce::String& takeId,
                    const juce::AudioBuffer<float>& audio,
                    double sampleRate,
                    juce::String& outRelativeFile,
                    juce::String& outError) const;

    // Writes the companion 24-bit dry (DI) WAV for a take
    // ("takes/<sectionId>-<takeId>-dry.wav") using the same atomic rename.
    bool writeDryTake (const juce::String& songId,
                       const juce::String& sectionId,
                       const juce::String& takeId,
                       const juce::AudioBuffer<float>& audio,
                       double sampleRate,
                       juce::String& outRelativeFile,
                       juce::String& outError) const;

    // Reads and (when needed) resamples a take to `targetSampleRate`.
    bool loadTake (const juce::String& songId,
                   const SongTake& take,
                   double targetSampleRate,
                   std::shared_ptr<juce::AudioBuffer<float>>& outAudio,
                   double& outSampleRate,
                   std::vector<float>& outPeaks,
                   juce::String& outError) const;

    bool deleteTake (const juce::String& songId, const SongTake& take) const;
    // Moves a take into the song's trash folder (used when a section is
    // removed, so a structural edit can never destroy audio). Deleted when
    // the whole song is deleted.
    bool trashTake (const juce::String& songId, const SongTake& take) const;
    bool deleteSongFolder (const juce::String& songId) const;

    // Sum of the take file sizes (for the per-song storage cap).
    int64_t getSongBytes (const juce::String& songId) const;

    static juce::String sanitiseId (const juce::String& raw, int maxChars = 32);

private:
    juce::File root;
};