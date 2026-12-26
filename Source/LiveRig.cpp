#include "LiveRig.h"

#include <algorithm>

namespace
{
juce::File defaultLiveRigsRoot()
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Retrokielto")
               .getChildFile ("live-rigs");
}

juce::String readStr (const juce::DynamicObject& obj, const char* key, const juce::String& fallback = {})
{
    const auto v = obj.getProperty (key);
    return v.isString() ? v.toString() : fallback;
}

int readInt (const juce::DynamicObject& obj, const char* key, int fallback = 0)
{
    const auto v = obj.getProperty (key);
    return v.isVoid() ? fallback : static_cast<int> (v);
}

double readDbl (const juce::DynamicObject& obj, const char* key, double fallback = 0.0)
{
    const auto v = obj.getProperty (key);
    return v.isVoid() ? fallback : static_cast<double> (v);
}

bool readBool (const juce::DynamicObject& obj, const char* key, bool fallback = false)
{
    const auto v = obj.getProperty (key);
    return v.isVoid() ? fallback : static_cast<bool> (v);
}
} // namespace

LiveRigStore::LiveRigStore (juce::File rootFolder)
    : root (rootFolder.getFullPathName().isEmpty() ? defaultLiveRigsRoot() : std::move (rootFolder))
{
}

juce::String LiveRigStore::sanitiseId (const juce::String& raw, int maxChars)
{
    juce::String result;
    for (auto c : raw)
    {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                     || (c >= '0' && c <= '9') || c == '_' || c == '-';
        if (ok)
            result += c;
        else if (c == ' ')
            result += '-';
        if (result.length() >= maxChars)
            break;
    }
    return result.trimCharactersAtStart ("-").trimCharactersAtEnd ("-");
}

juce::File LiveRigStore::resolveRigFile (const juce::String& id) const
{
    const auto safe = sanitiseId (id);
    if (safe.isEmpty())
        return {};
    const auto file = root.getChildFile (safe + ".json");
    return file.isAChildOf (root) ? file : juce::File();
}

LiveRigDocument LiveRigStore::sanitise (const LiveRigDocument& input)
{
    LiveRigDocument out;
    out.version = LiveRigDocument::currentVersion;
    out.name = input.name.trim().substring (0, 80);
    if (out.name.isEmpty())
        out.name = "Untitled Rig";
    out.id = sanitiseId (input.id.isNotEmpty() ? input.id : out.name.toLowerCase());
    if (out.id.isEmpty())
        out.id = "rig";
    out.chainsState = input.chainsState;
    out.color = input.color.trim().substring (0, 32);
    out.tags = input.tags.trim().substring (0, 256);
    out.comments = input.comments.trim().substring (0, 2000);
    out.favourite = input.favourite;
    out.updatedAt = input.updatedAt.trim().substring (0, 64);

    const int numScenes = static_cast<int> (juce::jmin<size_t> (
        input.scenes.size(), static_cast<size_t> (LiveRigDocument::maxScenes)));
    for (int i = 0; i < numScenes; ++i)
    {
        const auto& s = input.scenes[static_cast<size_t> (i)];
        LiveScene clean;
        clean.name = s.name.trim().substring (0, 40);
        if (clean.name.isEmpty())
            clean.name = "Scene " + juce::String (i + 1);
        clean.bpm = (s.bpm > 0.0f) ? juce::jlimit (20.0f, 300.0f, s.bpm) : 0.0f;
        clean.clockAction = (s.clockAction == "start" || s.clockAction == "stop")
            ? s.clockAction : juce::String ("keep");
        clean.drumPcChannel = juce::jlimit (1, 16, s.drumPcChannel);
        clean.drumPcProgram = (s.drumPcProgram >= 0) ? juce::jlimit (0, 127, s.drumPcProgram) : -1;
        for (const auto& c : s.chains)
        {
            if (c.chainId.trim().isEmpty())
                continue;
            LiveChainOverride ov;
            ov.chainId = c.chainId.trim().substring (0, 32);
            ov.inputMuted = c.inputMuted;
            ov.hardMuted = c.hardMuted;
            ov.volumeDb = juce::jlimit (-60.0f, 12.0f, c.volumeDb);
            ov.wantsMidi = c.wantsMidi;
            ov.slotBypasses = c.slotBypasses;
            clean.chains.push_back (std::move (ov));
        }
        out.scenes.push_back (std::move (clean));
    }

    const int numStomps = static_cast<int> (juce::jmin<size_t> (
        input.stompboxes.size(), static_cast<size_t> (LiveRigDocument::maxStompboxes)));
    for (int i = 0; i < numStomps; ++i)
    {
        const auto& st = input.stompboxes[static_cast<size_t> (i)];
        LiveStompbox clean;
        clean.label = st.label.trim().substring (0, 32);
        clean.target = (st.target == "chainMute" || st.target == "slotBypass")
            ? st.target : juce::String ("chainInput");
        clean.chainId = st.chainId.trim().substring (0, 32);
        clean.slotIndex = juce::jmax (0, st.slotIndex);
        out.stompboxes.push_back (std::move (clean));
    }

    return out;
}

juce::var LiveRigStore::sceneToVar (const LiveScene& scene)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("name", scene.name);
    obj->setProperty ("bpm", static_cast<double> (scene.bpm));
    obj->setProperty ("clockAction", scene.clockAction);
    obj->setProperty ("drumPcChannel", scene.drumPcChannel);
    obj->setProperty ("drumPcProgram", scene.drumPcProgram);

    juce::Array<juce::var> chainsArr;
    for (const auto& c : scene.chains)
    {
        auto* cObj = new juce::DynamicObject();
        cObj->setProperty ("chainId", c.chainId);
        cObj->setProperty ("inputMuted", c.inputMuted);
        cObj->setProperty ("hardMuted", c.hardMuted);
        cObj->setProperty ("volumeDb", static_cast<double> (c.volumeDb));
        cObj->setProperty ("wantsMidi", c.wantsMidi);
        juce::Array<juce::var> bypassArr;
        for (bool b : c.slotBypasses)
            bypassArr.add (b);
        cObj->setProperty ("slotBypasses", juce::var (bypassArr));
        chainsArr.add (juce::var (cObj));
    }
    obj->setProperty ("chains", juce::var (chainsArr));
    return juce::var (obj);
}

LiveScene LiveRigStore::sceneFromVar (const juce::var& v)
{
    LiveScene s;
    const auto* obj = v.getDynamicObject();
    if (obj == nullptr)
        return s;
    s.name = readStr (*obj, "name");
    s.bpm = static_cast<float> (readDbl (*obj, "bpm", 0.0));
    s.clockAction = readStr (*obj, "clockAction", "keep");
    s.drumPcChannel = readInt (*obj, "drumPcChannel", 1);
    s.drumPcProgram = readInt (*obj, "drumPcProgram", -1);
    if (const auto* arr = obj->getProperty ("chains").getArray())
    {
        for (const auto& entry : *arr)
        {
            const auto* cObj = entry.getDynamicObject();
            if (cObj == nullptr)
                continue;
            LiveChainOverride ov;
            ov.chainId = readStr (*cObj, "chainId");
            ov.inputMuted = readBool (*cObj, "inputMuted", false);
            ov.hardMuted = readBool (*cObj, "hardMuted", false);
            ov.volumeDb = static_cast<float> (readDbl (*cObj, "volumeDb", 0.0));
            ov.wantsMidi = readBool (*cObj, "wantsMidi", true);
            if (const auto* bArr = cObj->getProperty ("slotBypasses").getArray())
                for (const auto& bv : *bArr)
                    ov.slotBypasses.push_back (static_cast<bool> (bv));
            s.chains.push_back (std::move (ov));
        }
    }
    return s;
}

juce::var LiveRigStore::stompboxToVar (const LiveStompbox& stomp)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("label", stomp.label);
    obj->setProperty ("target", stomp.target);
    obj->setProperty ("chainId", stomp.chainId);
    obj->setProperty ("slotIndex", stomp.slotIndex);
    return juce::var (obj);
}

LiveStompbox LiveRigStore::stompboxFromVar (const juce::var& v)
{
    LiveStompbox st;
    const auto* obj = v.getDynamicObject();
    if (obj == nullptr)
        return st;
    st.label = readStr (*obj, "label");
    st.target = readStr (*obj, "target", "chainInput");
    st.chainId = readStr (*obj, "chainId");
    st.slotIndex = readInt (*obj, "slotIndex", 0);
    return st;
}

juce::var LiveRigStore::toVar (const LiveRigDocument& rig)
{
    const auto clean = sanitise (rig);
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("version", clean.version);
    obj->setProperty ("id", clean.id);
    obj->setProperty ("name", clean.name);
    obj->setProperty ("chainsState", clean.chainsState);

    juce::Array<juce::var> scenesArr;
    for (const auto& s : clean.scenes)
        scenesArr.add (sceneToVar (s));
    obj->setProperty ("scenes", juce::var (scenesArr));

    juce::Array<juce::var> stompsArr;
    for (const auto& st : clean.stompboxes)
        stompsArr.add (stompboxToVar (st));
    obj->setProperty ("stompboxes", juce::var (stompsArr));
    obj->setProperty ("color", clean.color);
    obj->setProperty ("tags", clean.tags);
    obj->setProperty ("comments", clean.comments);
    obj->setProperty ("favourite", clean.favourite);
    obj->setProperty ("updatedAt", clean.updatedAt);

    return juce::var (obj);
}

bool LiveRigStore::fromVar (const juce::var& v, LiveRigDocument& outRig)
{
    const auto* obj = v.getDynamicObject();
    if (obj == nullptr)
        return false;

    const int ver = readInt (*obj, "version", 0);
    if (ver != LiveRigDocument::currentVersion)
        return false;

    LiveRigDocument raw;
    raw.version = ver;
    raw.id = readStr (*obj, "id");
    raw.name = readStr (*obj, "name");
    raw.chainsState = obj->getProperty ("chainsState");

    if (const auto* sArr = obj->getProperty ("scenes").getArray())
        for (const auto& sv : *sArr)
            raw.scenes.push_back (sceneFromVar (sv));

    if (const auto* stArr = obj->getProperty ("stompboxes").getArray())
        for (const auto& stv : *stArr)
            raw.stompboxes.push_back (stompboxFromVar (stv));

    // Rich metadata is optional on disk (absent in rigs saved before it
    // existed) and falls back to "" / false.
    raw.color = readStr (*obj, "color");
    raw.tags = readStr (*obj, "tags");
    raw.comments = readStr (*obj, "comments");
    raw.favourite = readBool (*obj, "favourite", false);
    raw.updatedAt = readStr (*obj, "updatedAt");

    outRig = sanitise (raw);
    return true;
}

std::vector<LiveRigSummary> LiveRigStore::listRigs() const
{
    std::vector<LiveRigSummary> list;
    if (! root.isDirectory())
        return list;

    auto files = root.findChildFiles (juce::File::findFiles, false, "*.json");
    files.sort();
    for (const auto& f : files)
    {
        const auto parsed = juce::JSON::parse (f.loadFileAsString());
        LiveRigDocument doc;
        if (! fromVar (parsed, doc))
            continue;
        LiveRigSummary sum;
        sum.id = f.getFileNameWithoutExtension();
        sum.name = doc.name;
        sum.sceneCount = static_cast<int> (doc.scenes.size());
        sum.stompboxCount = static_cast<int> (doc.stompboxes.size());
        sum.color = doc.color;
        sum.tags = doc.tags;
        sum.comments = doc.comments;
        sum.favourite = doc.favourite;
        sum.updatedAt = doc.updatedAt.trim();
        if (sum.updatedAt.isEmpty())
            sum.updatedAt = f.getLastModificationTime().toISO8601 (true);
        list.push_back (std::move (sum));
    }
    std::sort (list.begin(), list.end(), [] (const LiveRigSummary& a, const LiveRigSummary& b)
    {
        if (a.favourite != b.favourite)
            return a.favourite;
        if (a.updatedAt != b.updatedAt)
            return a.updatedAt > b.updatedAt;
        return a.name.compareIgnoreCase (b.name) < 0;
    });
    return list;
}

bool LiveRigStore::saveRig (const LiveRigDocument& rig, juce::String& outId, juce::String& outError) const
{
    outId.clear();
    outError.clear();

    if (! root.isDirectory() && ! root.createDirectory())
    {
        outError = "Could not create live-rigs folder: " + root.getFullPathName();
        return false;
    }

    auto clean = sanitise (rig);

    // Saving as new (no id supplied) must never clobber an existing rig:
    // suffix the name slug with -2, -3, ... until the file is free. An
    // explicit id (Update Rig) overwrites its own file as before.
    if (rig.id.trim().isEmpty())
    {
        const auto baseId = clean.id;
        auto id = baseId;
        int suffix = 2;
        while (resolveRigFile (id).existsAsFile())
        {
            id = baseId + "-" + juce::String (suffix);
            ++suffix;
        }
        clean.id = id;
    }
    clean.updatedAt = juce::Time::getCurrentTime().toISO8601 (true);

    const auto target = resolveRigFile (clean.id);
    if (target == juce::File())
    {
        outError = "Invalid rig id.";
        return false;
    }

    const auto json = juce::JSON::toString (toVar (clean), true);
    juce::TemporaryFile temp (target);
    {
        juce::FileOutputStream stream (temp.getFile());
        if (! stream.openedOk())
        {
            outError = "Could not open rig file for writing: " + target.getFullPathName();
            return false;
        }
        stream.writeText (json, false, false, "\n");
        stream.flush();
    }

    if (! temp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not finalise rig file: " + target.getFullPathName();
        return false;
    }

    outId = clean.id;
    return true;
}

bool LiveRigStore::updateRigMeta (const juce::String& id, const juce::String& name,
                                  const juce::String& color, const juce::String& tags,
                                  const juce::String& comments, bool favourite,
                                  juce::String& outError) const
{
    outError.clear();
    const auto file = resolveRigFile (id);
    if (file == juce::File() || ! file.existsAsFile())
    {
        outError = "Live rig not found.";
        return false;
    }

    const auto parsed = juce::JSON::parse (file.loadFileAsString());
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
    {
        outError = "Live rig file is corrupted.";
        return false;
    }

    // Only metadata fields change; chainsState / scenes / stompboxes (and
    // any other preserved properties, e.g. midiBindings) are written back
    // as-is from the parsed object.
    if (name.trim().isNotEmpty())
        obj->setProperty ("name", name.trim().substring (0, 80));
    obj->setProperty ("color", color.trim().substring (0, 32));
    obj->setProperty ("tags", tags.trim().substring (0, 256));
    obj->setProperty ("comments", comments.trim().substring (0, 2000));
    obj->setProperty ("favourite", favourite);
    obj->setProperty ("updatedAt", juce::Time::getCurrentTime().toISO8601 (true));

    juce::TemporaryFile temp (file);
    {
        juce::FileOutputStream stream (temp.getFile());
        if (! stream.openedOk())
        {
            outError = "Could not open rig file for writing: " + file.getFullPathName();
            return false;
        }
        stream.writeText (juce::JSON::toString (juce::var (obj), true), false, false, "\n");
        stream.flush();
    }

    if (! temp.overwriteTargetFileWithTemporary())
    {
        outError = "Could not finalise rig file: " + file.getFullPathName();
        return false;
    }

    return true;
}

bool LiveRigStore::loadRig (const juce::String& id, LiveRigDocument& outRig, juce::String& outError) const
{
    outError.clear();
    const auto file = resolveRigFile (id);
    if (file == juce::File() || ! file.existsAsFile())
    {
        outError = "Live rig file not found.";
        return false;
    }

    const auto parsed = juce::JSON::parse (file.loadFileAsString());
    if (! fromVar (parsed, outRig))
    {
        outError = "Live rig file is invalid or uses an unsupported version.";
        return false;
    }
    outRig.id = file.getFileNameWithoutExtension();
    if (outRig.updatedAt.isEmpty())
        outRig.updatedAt = file.getLastModificationTime().toISO8601 (true);
    return true;
}

bool LiveRigStore::deleteRig (const juce::String& id) const
{
    const auto file = resolveRigFile (id);
    if (file == juce::File())
        return false;
    return ! file.existsAsFile() || file.deleteFile();
}
