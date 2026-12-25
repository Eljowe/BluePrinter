#include "SongStore.h"

#include <algorithm>
#include <iterator>

namespace
{
constexpr int maxSongs        = 64;
constexpr int maxSections     = 64;
constexpr int maxTotalBars    = 512;
constexpr int maxChords       = 32;
constexpr int maxNameChars    = 80;
constexpr int maxSectionName  = 40;
constexpr int maxIdeaChars    = 200;
constexpr int maxLyricsChars  = 2000;
constexpr int maxSymbolChars  = 12;
constexpr int maxChordName    = 40;
constexpr int maxIdChars      = 32;
constexpr int maxTakeIdChars  = 32;
constexpr int maxTakeFileChars = 160;

constexpr int allowedBars[] = { 1, 2, 4, 8, 12, 16 };

bool containsId (const std::vector<juce::String>& ids, const juce::String& id)
{
    return std::find (ids.begin(), ids.end(), id) != ids.end();
}

bool containsInt (const std::vector<int>& ids, int id)
{
    return std::find (ids.begin(), ids.end(), id) != ids.end();
}

int clampInt (int value, int lo, int hi)
{
    return juce::jlimit (lo, hi, value);
}

juce::String trimmedTo (const juce::String& value, int maxChars)
{
    return value.trim().substring (0, maxChars);
}

// Section bars are loopable counts: the nearest allowed value, clamped into
// the 1..16 range. Ties pick the smaller value (deterministic).
int normaliseBars (int bars)
{
    const int target = clampInt (bars, 1, 16);
    int best = allowedBars[0];
    int bestDistance = std::abs (best - target);

    for (int candidate : allowedBars)
    {
        const int distance = std::abs (candidate - target);
        if (distance < bestDistance)
        {
            best = candidate;
            bestDistance = distance;
        }
    }
    return best;
}

bool isIdChar (juce::juce_wchar c)
{
    return (c >= 'A' && c <= 'Z')
        || (c >= 'a' && c <= 'z')
        || (c >= '0' && c <= '9')
        || c == '_' || c == '-';
}

juce::String sanitiseId (const juce::String& raw, int maxChars = maxIdChars)
{
    juce::String result;
    for (auto c : raw)
    {
        if (isIdChar (c))
            result += c;
        if (result.length() >= maxChars)
            break;
    }
    return result;
}

std::vector<SongChord> sanitiseChords (const std::vector<SongChord>& chords, int bars)
{
    std::vector<SongChord> result;
    std::vector<int> seenBars;

    for (const auto& chord : chords)
    {
        if (static_cast<int> (result.size()) >= maxChords)
            break;
        if (chord.bar < 0 || chord.bar >= bars || containsInt (seenBars, chord.bar))
            continue;

        auto symbol = trimmedTo (chord.symbol, maxSymbolChars);
        if (symbol.isEmpty())
            continue;

        SongChord entry;
        entry.bar = chord.bar;
        entry.symbol = symbol;
        entry.name = trimmedTo (chord.name, maxChordName);
        result.push_back (std::move (entry));
        seenBars.push_back (chord.bar);
    }

    std::sort (result.begin(), result.end(),
               [] (const SongChord& a, const SongChord& b) { return a.bar < b.bar; });
    return result;
}

float sanitiseRecordedBpm (float bpm)
{
    if (! (bpm > 0.0f))
        return 0.0f;
    return juce::jlimit (20.0f, 300.0f, bpm);
}

// A take file is a relative WAV under the song folder. Absolute paths, `..`
// and path separators other than `/` are rejected here; SongAudioStore also
// checks the resolved path with File::isAChildOf before any disk access.
bool isSafeTakeFile (const juce::String& file)
{
    if (file.isEmpty() || file.length() > maxTakeFileChars
        || file.contains ("..") || file.startsWith ("/")
        || file.contains ("\\") || file.contains (":"))
        return false;
    if (! file.startsWith ("takes/") || ! file.endsWithIgnoreCase (".wav"))
        return false;
    for (auto c : file)
        if (! (isIdChar (c) || c == '/' || c == '.'))
            return false;
    return true;
}

std::vector<SongTake> sanitiseTakes (const std::vector<SongTake>& takes)
{
    std::vector<SongTake> result;
    std::vector<juce::String> ids;

    for (const auto& take : takes)
    {
        if (static_cast<int> (result.size()) >= SongStore::maxTakesPerSection)
            break;
        if (take.lengthSamples <= 0 || take.sampleRate <= 0.0 || ! isSafeTakeFile (take.file))
            continue;

        SongTake entry;
        entry.id = sanitiseId (take.id, maxTakeIdChars);
        if (entry.id.isEmpty() || containsId (ids, entry.id))
        {
            int n = 1;
            do
            {
                entry.id = "t" + juce::String (n++);
            }
            while (containsId (ids, entry.id));
        }
        ids.push_back (entry.id);

        entry.file = take.file;
        entry.dryFile = isSafeTakeFile (take.dryFile) ? take.dryFile : juce::String();
        entry.lengthSamples = juce::jlimit (static_cast<int64_t> (1),
                                            static_cast<int64_t> (10000000000LL),
                                            take.lengthSamples);
        entry.sampleRate = juce::jlimit (8000.0, 192000.0, take.sampleRate);
        entry.bars = clampInt (take.bars, 1, 16);
        entry.recordedBpm = sanitiseRecordedBpm (take.recordedBpm);
        entry.sourceSnippetId = take.sourceSnippetId > 0 ? take.sourceSnippetId : 0;
        entry.createdAt = take.createdAt.toMilliseconds() > 0
            ? take.createdAt : juce::Time::getCurrentTime();
        result.push_back (std::move (entry));
    }

    return result;
}
// One song, fully sanitised. `usedSectionIds` is mutated so a deterministic
// fallback ("s1", "s2", …) never collides with a valid earlier id.
Song sanitiseSong (const Song& input)
{
    Song song;
    song.version = 2;
    song.id = sanitiseId (input.id);
    song.name = trimmedTo (input.name, maxNameChars);
    song.keyRoot = clampInt (input.keyRoot, 0, 11);
    song.keyScale = input.keyScale == "minor" ? "minor" : "major";
    song.bpm = juce::jlimit (20.0f, 300.0f, input.bpm);
    song.liveRigId = sanitiseId (input.liveRigId, 48);
    song.defaultSceneIndex = clampInt (input.defaultSceneIndex, 0, 7);

    const int numerator = clampInt (input.numerator, 1, 16);
    song.numerator = numerator;

    switch (input.denominator)
    {
        case 1: case 2: case 4: case 8: case 16:
            song.denominator = input.denominator;
            break;
        default:
            song.denominator = 4;
            break;
    }

    std::vector<juce::String> usedSectionIds;
    int totalBars = 0;

    for (const auto& section : input.sections)
    {
        if (static_cast<int> (song.sections.size()) >= maxSections)
            break;

        const int bars = normaliseBars (section.bars);
        if (totalBars + bars > maxTotalBars)
            break;
        totalBars += bars;

        SongSection entry;
        entry.id = sanitiseId (section.id);
        if (entry.id.isEmpty() || containsId (usedSectionIds, entry.id))
        {
            int n = 1;
            do
            {
                entry.id = "s" + juce::String (n++);
            }
            while (containsId (usedSectionIds, entry.id));
        }
        usedSectionIds.push_back (entry.id);

        entry.name = trimmedTo (section.name, maxSectionName);
        if (entry.name.isEmpty())
            entry.name = "Section " + juce::String (song.sections.size() + 1);

        entry.bars = bars;
        entry.chords = sanitiseChords (section.chords, bars);
        entry.idea = trimmedTo (section.idea, maxIdeaChars);
        entry.lyrics = trimmedTo (section.lyrics, maxLyricsChars);
        entry.snippetId = section.snippetId > 0 ? section.snippetId : 0;
        entry.recordedBpm = sanitiseRecordedBpm (section.recordedBpm);
        entry.recordedBars = clampInt (section.recordedBars, 0, 16);
        entry.takes = sanitiseTakes (section.takes);
        entry.activeTakeId = sanitiseId (section.activeTakeId, maxTakeIdChars);

        if (! entry.takes.empty())
        {
            const bool found = std::any_of (entry.takes.begin(), entry.takes.end(),
                                            [&entry] (const SongTake& t)
                                            { return t.id == entry.activeTakeId; });
            if (! found)
                entry.activeTakeId = entry.takes.front().id;
        }
        else
        {
            entry.activeTakeId.clear();
        }

        song.sections.push_back (std::move (entry));
    }

    return song;
}

juce::String nextNumericId (const std::vector<Song>& songs)
{
    int n = 1;
    for (;;)
    {
        const auto candidate = juce::String (n);
        const bool taken = std::any_of (songs.begin(), songs.end(),
                                        [&candidate] (const Song& s) { return s.id == candidate; });
        if (! taken)
            return candidate;
        ++n;
    }
}

double readDouble (const juce::DynamicObject& object, const char* name, double fallback)
{
    const auto& value = object.getProperty (name);
    return value.isVoid() ? fallback : static_cast<double> (value);
}

int readInt (const juce::DynamicObject& object, const char* name, int fallback)
{
    const auto& value = object.getProperty (name);
    return value.isVoid() ? fallback : static_cast<int> (value);
}

juce::String readString (const juce::DynamicObject& object, const char* name, const juce::String& fallback = {})
{
    const auto& value = object.getProperty (name);
    return value.isVoid() ? fallback : value.toString();
}
} // namespace

void SongStore::clear()
{
    songs.clear();
}

const Song* SongStore::find (const juce::String& id) const
{
    for (const auto& song : songs)
        if (song.id == id)
            return &song;
    return nullptr;
}

const Song* SongStore::findSanitised (const juce::String& rawId) const
{
    return find (sanitiseId (rawId));
}

Song SongStore::mergeFrontendDocument (const Song& incoming, const Song* stored)
{
    Song merged = incoming;

    if (stored == nullptr)
    {
        // A brand-new song can never arrive with audio.
        for (auto& section : merged.sections)
        {
            section.takes.clear();
            section.activeTakeId.clear();
        }
        return merged;
    }

    std::vector<SongSection> result;
    result.reserve (incoming.sections.size() + stored->sections.size());

    for (const auto& section : incoming.sections)
    {
        const SongSection* existing = nullptr;
        for (const auto& candidate : stored->sections)
            if (candidate.id == section.id)
            {
                existing = &candidate;
                break;
            }

        if (existing != nullptr)
        {
            SongSection copy = section;
            copy.takes = existing->takes;
            copy.activeTakeId = existing->activeTakeId;
            result.push_back (std::move (copy));
            continue;
        }

        // Unknown to the store: a new section. If the incoming copy carries
        // takes it is a stale copy of a section that was deleted while the
        // save was in flight; drop it rather than resurrecting the audio.
        if (! section.takes.empty())
            continue;

        SongSection copy = section;
        copy.activeTakeId.clear();
        result.push_back (std::move (copy));
    }

    // A stored section the incoming document does not know yet (an add or
    // duplicate save still in flight) is kept, after its stored predecessor
    // when that is present so the order stays sensible.
    for (size_t storedIndex = 0; storedIndex < stored->sections.size(); ++storedIndex)
    {
        const auto& section = stored->sections[storedIndex];
        const bool present = std::any_of (result.begin(), result.end(),
                                          [&section] (const SongSection& s) { return s.id == section.id; });
        if (present)
            continue;

        size_t insertAt = 0;
        for (size_t previous = storedIndex; previous > 0; --previous)
        {
            const auto& predecessor = stored->sections[previous - 1];
            const auto found = std::find_if (result.begin(), result.end(),
                                             [&predecessor] (const SongSection& s) { return s.id == predecessor.id; });
            if (found != result.end())
            {
                insertAt = static_cast<size_t> (std::distance (result.begin(), found)) + 1;
                break;
            }
        }
        result.insert (result.begin() + static_cast<std::ptrdiff_t> (insertAt), section);
    }

    merged.sections = std::move (result);
    return merged;
}

bool SongStore::upsert (const Song& input)
{
    if (input.name.trim().isEmpty())
        return false;

    Song source = input;
    source.id = sanitiseId (source.id);
    if (source.id.isEmpty())
        source.id = nextNumericId (songs);

    const bool exists = find (source.id) != nullptr;
    if (! exists && static_cast<int> (songs.size()) >= maxSongs)
        return false;

    auto sanitised = sanitiseSong (source);
    if (sanitised.name.isEmpty())
        return false;

    for (auto& song : songs)
    {
        if (song.id == sanitised.id)
        {
            song = std::move (sanitised);
            return true;
        }
    }

    songs.push_back (std::move (sanitised));
    return true;
}

bool SongStore::remove (const juce::String& id)
{
    for (auto it = songs.begin(); it != songs.end(); ++it)
    {
        if (it->id == id)
        {
            songs.erase (it);
            return true;
        }
    }
    return false;
}

bool SongStore::prune (const std::vector<int>& validSnippetIds)
{
    bool changed = false;

    for (auto& song : songs)
    {
        for (auto& section : song.sections)
        {
            if (section.snippetId > 0 && ! containsInt (validSnippetIds, section.snippetId))
            {
                section.snippetId = 0;
                section.recordedBpm = 0.0f;
                section.recordedBars = 0;
                changed = true;
            }
        }
    }

    return changed;
}
juce::String SongStore::toJson() const
{
    juce::Array<juce::var> arr;

    for (const auto& song : songs)
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("version", 2);
        obj->setProperty ("id", song.id);
        obj->setProperty ("name", song.name);
        obj->setProperty ("keyRoot", song.keyRoot);
        obj->setProperty ("keyScale", song.keyScale);
        obj->setProperty ("bpm", static_cast<double> (song.bpm));
        obj->setProperty ("numerator", song.numerator);
        obj->setProperty ("denominator", song.denominator);
        if (song.liveRigId.isNotEmpty())
            obj->setProperty ("liveRigId", song.liveRigId);
        obj->setProperty ("defaultSceneIndex", song.defaultSceneIndex);

        juce::Array<juce::var> sections;
        for (const auto& section : song.sections)
        {
            auto* sectionObj = new juce::DynamicObject();
            sectionObj->setProperty ("id", section.id);
            sectionObj->setProperty ("name", section.name);
            sectionObj->setProperty ("bars", section.bars);

            juce::Array<juce::var> chords;
            for (const auto& chord : section.chords)
            {
                auto* chordObj = new juce::DynamicObject();
                chordObj->setProperty ("bar", chord.bar);
                chordObj->setProperty ("symbol", chord.symbol);
                chordObj->setProperty ("name", chord.name);
                chords.add (juce::var (chordObj));
            }
            sectionObj->setProperty ("chords", juce::var (chords));
            sectionObj->setProperty ("idea", section.idea);
            sectionObj->setProperty ("lyrics", section.lyrics);
            sectionObj->setProperty ("snippetId", section.snippetId);
            sectionObj->setProperty ("recordedBpm", static_cast<double> (section.recordedBpm));
            sectionObj->setProperty ("recordedBars", section.recordedBars);

            juce::Array<juce::var> takes;
            for (const auto& take : section.takes)
            {
                auto* takeObj = new juce::DynamicObject();
                takeObj->setProperty ("id", take.id);
                takeObj->setProperty ("file", take.file);
                if (take.dryFile.isNotEmpty())
                    takeObj->setProperty ("dryFile", take.dryFile);
                takeObj->setProperty ("lengthSamples", static_cast<double> (take.lengthSamples));
                takeObj->setProperty ("sampleRate", take.sampleRate);
                takeObj->setProperty ("bars", take.bars);
                takeObj->setProperty ("recordedBpm", static_cast<double> (take.recordedBpm));
                takeObj->setProperty ("sourceSnippetId", take.sourceSnippetId);
                takeObj->setProperty ("createdAt", take.createdAt.toISO8601 (true));
                takes.add (juce::var (takeObj));
            }
            sectionObj->setProperty ("takes", juce::var (takes));
            sectionObj->setProperty ("activeTakeId", section.activeTakeId);

            sections.add (juce::var (sectionObj));
        }

        obj->setProperty ("sections", juce::var (sections));
        arr.add (juce::var (obj));
    }

    return juce::JSON::toString (juce::var (arr));
}

void SongStore::fromJson (const juce::String& json)
{
    clear();

    const auto parsed = juce::JSON::parse (json);
    const juce::Array<juce::var>* arr = parsed.getArray();

    // Tolerate a wrapper object ({ "songs": [...] }) as well as the bare
    // array the store writes. Unknown fields are ignored throughout.
    if (arr == nullptr)
        if (const auto* obj = parsed.getDynamicObject())
            arr = obj->getProperty ("songs").getArray();

    if (arr == nullptr)
        return;

    for (const auto& value : *arr)
    {
        const auto* obj = value.getDynamicObject();
        if (obj == nullptr)
            continue;

        Song song;
        song.version = readInt (*obj, "version", 1);
        song.id = readString (*obj, "id");
        song.name = readString (*obj, "name");
        song.keyRoot = readInt (*obj, "keyRoot", 0);
        song.keyScale = readString (*obj, "keyScale", "major");
        song.bpm = static_cast<float> (readDouble (*obj, "bpm", 120.0));
        song.numerator = readInt (*obj, "numerator", 4);
        song.denominator = readInt (*obj, "denominator", 4);
        song.liveRigId = readString (*obj, "liveRigId");
        song.defaultSceneIndex = readInt (*obj, "defaultSceneIndex", 0);

        if (const auto* sections = obj->getProperty ("sections").getArray())
        {
            for (const auto& sectionValue : *sections)
            {
                const auto* sectionObj = sectionValue.getDynamicObject();
                if (sectionObj == nullptr)
                    continue;

                SongSection section;
                section.id = readString (*sectionObj, "id");
                section.name = readString (*sectionObj, "name");
                section.bars = readInt (*sectionObj, "bars", 8);
                section.idea = readString (*sectionObj, "idea");
                section.lyrics = readString (*sectionObj, "lyrics");
                section.snippetId = readInt (*sectionObj, "snippetId", 0);
                section.recordedBpm = static_cast<float> (readDouble (*sectionObj, "recordedBpm", 0.0));
                section.recordedBars = readInt (*sectionObj, "recordedBars", 0);
                section.activeTakeId = readString (*sectionObj, "activeTakeId");

                if (const auto* takes = sectionObj->getProperty ("takes").getArray())
                {
                    for (const auto& takeValue : *takes)
                    {
                        const auto* takeObj = takeValue.getDynamicObject();
                        if (takeObj == nullptr)
                            continue;

                        SongTake take;
                        take.id = readString (*takeObj, "id");
                        take.file = readString (*takeObj, "file");
                        take.dryFile = readString (*takeObj, "dryFile");
                        take.lengthSamples = static_cast<int64_t> (readDouble (*takeObj, "lengthSamples", 0.0));
                        take.sampleRate = readDouble (*takeObj, "sampleRate", 0.0);
                        take.bars = readInt (*takeObj, "bars", 0);
                        take.recordedBpm = static_cast<float> (readDouble (*takeObj, "recordedBpm", 0.0));
                        take.sourceSnippetId = readInt (*takeObj, "sourceSnippetId", 0);
                        const auto createdAt = readString (*takeObj, "createdAt");
                        if (createdAt.isNotEmpty())
                            take.createdAt = juce::Time::fromISO8601 (createdAt);
                        section.takes.push_back (std::move (take));
                    }
                }

                if (const auto* chords = sectionObj->getProperty ("chords").getArray())
                {
                    for (const auto& chordValue : *chords)
                    {
                        const auto* chordObj = chordValue.getDynamicObject();
                        if (chordObj == nullptr)
                            continue;

                        SongChord chord;
                        chord.bar = readInt (*chordObj, "bar", 0);
                        chord.symbol = readString (*chordObj, "symbol");
                        chord.name = readString (*chordObj, "name");
                        section.chords.push_back (std::move (chord));
                    }
                }

                song.sections.push_back (std::move (section));
            }
        }

        // The upsert path sanitises and gives a blank/duplicate id a fresh
        // numeric fallback; duplicate restored songs replace the earlier one.
        if (song.name.trim().isNotEmpty())
            upsert (song);
    }
}