#include "WebViewEditor.h"
#include "ChainRouting.h"
#include "EditorWindowMath.h"
#include "PluginChain.h"
#include "Vst3Library.h"
#include "Tuner.h"

namespace
{
// A DialogWindow that routes the native close (X) button to a
// std::function, so the editor can drop the matching entry from
// vst3EditorWindows. The default DialogWindow::closeButtonPressed()
// only hides the window, which leaves a dangling unique_ptr in the
// map and makes the next "Edit" click a no-op.
class Vst3EditorWindow : public juce::DialogWindow
{
public:
    Vst3EditorWindow (const juce::String& name,
                      juce::Colour bg,
                      bool escapeCloses,
                      bool hasTitleBar)
        : juce::DialogWindow (name, bg, escapeCloses, hasTitleBar)
    {
    }

    std::function<void()> onCloseRequested;

    // The plugin instance this window edits. Used by rekeyVst3EditorWindows
    // to reattach the window to its slot after a move, since the slot index
    // (the map key) shifts while the instance itself survives.
    juce::AudioPluginInstance* pluginPtr = nullptr;

    void closeButtonPressed() override
    {
        if (onCloseRequested)
            onCloseRequested();
        else
            juce::DialogWindow::closeButtonPressed();
    }
};

// Windows-style Maximise / Restore title-bar button (single square when
// restored, overlapping double square when maximised). Anchors to the
// DocumentWindow's Close button so the right-hand cluster always stays in
// standard Windows order: [ Minimise ] [ Maximise ] [ Close ].
class TitleBarMaximiseButton : public juce::Button,
                               private juce::ComponentListener
{
public:
    TitleBarMaximiseButton (juce::Button* closeBtn, juce::Button* minBtn)
        : juce::Button ("Maximise"), closeButton (closeBtn), minimiseButton (minBtn)
    {
        setMouseCursor (juce::MouseCursor::PointingHandCursor);
        if (closeButton != nullptr)
            closeButton->addComponentListener (this);
        if (minimiseButton != nullptr)
            minimiseButton->addComponentListener (this);
    }

    ~TitleBarMaximiseButton() override
    {
        if (closeButton != nullptr)
            closeButton->removeComponentListener (this);
        if (minimiseButton != nullptr)
            minimiseButton->removeComponentListener (this);
    }

    void syncToAnchor()
    {
        if (syncing || closeButton == nullptr)
            return;

        const auto cb = closeButton->getBounds();
        if (cb.getWidth() <= 0 || cb.getHeight() <= 0)
            return;

        syncing = true;
        const int step = cb.getWidth() + 2;
        // Middle slot: immediately left of Close.
        setBounds (cb.translated (-step, 0));
        // Leftmost slot: immediately left of Maximise.
        if (minimiseButton != nullptr)
            minimiseButton->setBounds (cb.translated (-2 * step, 0));
        syncing = false;
    }

    void paintButton (juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        const auto bounds = getLocalBounds().toFloat();

        if (shouldDrawButtonAsDown)
        {
            g.setColour (juce::Colours::white.withAlpha (0.18f));
            g.fillRoundedRectangle (bounds.reduced (2.0f), 3.0f);
        }
        else if (shouldDrawButtonAsHighlighted)
        {
            g.setColour (juce::Colours::white.withAlpha (0.10f));
            g.fillRoundedRectangle (bounds.reduced (2.0f), 3.0f);
        }

        const auto iconColour = shouldDrawButtonAsHighlighted
            ? juce::Colour (0xffffffff)
            : juce::Colour (0xffc8c6be);
        g.setColour (iconColour);

        const auto centre = bounds.getCentre();
        if (! getToggleState())
        {
            // Single rectangle (Maximise)
            const auto rect = juce::Rectangle<float> (9.0f, 9.0f).withCentre (centre);
            g.drawRect (rect, 1.4f);
        }
        else
        {
            // Overlapping double rectangle (Restore)
            const auto front = juce::Rectangle<float> (7.5f, 7.5f)
                                   .withCentre (centre.translated (-1.2f, 1.2f));
            const auto back  = front.translated (2.6f, -2.6f);

            // Draw only the peeking top + right edges of the back square
            juce::Path backPath;
            backPath.startNewSubPath (back.getX(), front.getY());
            backPath.lineTo (back.getX(), back.getY());
            backPath.lineTo (back.getRight(), back.getY());
            backPath.lineTo (back.getRight(), back.getBottom());
            backPath.lineTo (front.getRight(), back.getBottom());
            g.strokePath (backPath, juce::PathStrokeType (1.3f));

            g.drawRect (front, 1.35f);
        }
    }

private:
    void componentMovedOrResized (juce::Component&, bool, bool) override
    {
        syncToAnchor();
    }

    juce::Component::SafePointer<juce::Button> closeButton;
    juce::Component::SafePointer<juce::Button> minimiseButton;
    bool syncing = false;
};

juce::String getMimeTypeForExtension(const juce::String& extension)
{
    if (extension == ".html") return "text/html";
    if (extension == ".js" || extension == ".mjs") return "text/javascript";
    if (extension == ".css") return "text/css";
    if (extension == ".json") return "application/json";
    if (extension == ".svg") return "image/svg+xml";
    if (extension == ".png") return "image/png";
    if (extension == ".jpg" || extension == ".jpeg") return "image/jpeg";
    if (extension == ".woff2") return "font/woff2";
    if (extension == ".woff") return "font/woff";
    return "application/octet-stream";
}

// The walk-up search below finds *any* WebUI/dist/index.html relative to the
// host process, so it can pick up a different plugin's UI (e.g. Obstacle's
// dist when this plugin's host process is launched from another JUCE
// project's directory). Reject candidates that are not this plugin's built
// UI.
bool isBluePrinterWebUi(const juce::File& indexHtml)
{
    juce::FileInputStream stream(indexHtml);
    if (!stream.openedOk())
        return false;

    auto head = stream.readString().substring(0, 4096);
    return head.containsIgnoreCase("BluePrinter");
}

// Look for this plugin's WebUI dist inside `dir`, accepting either a
// repo-style layout (WebUI/dist next to the executable or in a parent
// folder) or the VST3 bundle layout (Contents/Resources/WebUI/dist inside
// the .vst3 bundle). Rejects candidates that are not this plugin's built
// UI (see isBluePrinterWebUi).
juce::File findDistIndexIn(const juce::File& dir)
{
    auto repoCandidate = dir.getChildFile("WebUI").getChildFile("dist").getChildFile("index.html");
    if (repoCandidate.existsAsFile() && isBluePrinterWebUi(repoCandidate))
        return repoCandidate;

    auto bundleCandidate = dir.getChildFile("Contents").getChildFile("Resources")
                               .getChildFile("WebUI").getChildFile("dist").getChildFile("index.html");
    if (bundleCandidate.existsAsFile() && isBluePrinterWebUi(bundleCandidate))
        return bundleCandidate;

    return {};
}

juce::File findLocalWebUiDistIndex()
{
    auto appFile = juce::File::getSpecialLocation(juce::File::currentApplicationFile);

    auto current = appFile.getParentDirectory();
    for (int i = 0; i < 10; ++i)
    {
        auto candidate = findDistIndexIn(current);
        if (candidate.existsAsFile())
            return candidate;

        if (current == current.getParentDirectory())
            break;

        current = current.getParentDirectory();
    }

    auto cwd = juce::File::getCurrentWorkingDirectory();
    for (int i = 0; i < 5; ++i)
    {
        auto candidate = findDistIndexIn(cwd);
        if (candidate.existsAsFile())
            return candidate;

        if (cwd == cwd.getParentDirectory())
            break;

        cwd = cwd.getParentDirectory();
    }

    return {};
}

// Read a string property from a juce::var (the type every
// event-listener payload is), returning `defaultValue` if the
// property is absent. var::operator[] has a const char* overload
// and returns a void var for missing keys, so the usual
// JS-style `data.chain ?? defaultValue` translates cleanly. A
// DynamicObject* also works because var has a converting
// constructor from ReferenceCountedObject*, which DynamicObject
// inherits from.
juce::String getStringProp (const juce::var& v, const char* name, const juce::String& defaultValue)
{
    const auto& prop = v[name];
    return prop.isVoid() ? defaultValue : prop.toString();
}

juce::var snippetToVar (const Snippet& s, bool melodyAnalysing)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("id", s.id);
    obj->setProperty ("name", s.name);
    obj->setProperty ("comments", s.comments);
    obj->setProperty ("sampleRate", s.sampleRate);
    obj->setProperty ("numChannels", s.numChannels);
    obj->setProperty ("numSamples", static_cast<double> (s.numSamples));
    obj->setProperty ("durationSeconds", s.sampleRate > 0.0 ? s.numSamples / s.sampleRate : 0.0);
    obj->setProperty ("createdAt", s.creationTime.toISO8601 (true));
    obj->setProperty ("savedPath", s.savedPath);
    obj->setProperty ("key", s.key);
    obj->setProperty ("keyConfidence", s.keyConfidence);
    obj->setProperty ("color", s.color);
    obj->setProperty ("gainDb", s.gainDb);
    obj->setProperty ("favourite", s.favourite);
    obj->setProperty ("hasDry", s.hasDry());
    // Extracted melody (0054): the card shows the count and draws the notes.
    obj->setProperty ("melodyCount", static_cast<int> (s.melody.size()));
    obj->setProperty ("melodyAnalysing", melodyAnalysing);

    juce::Array<juce::var> notesVar;
    notesVar.ensureStorageAllocated (s.detectedNotes.size());
    for (const auto& n : s.detectedNotes)
        notesVar.add (n);
    obj->setProperty ("notes", notesVar);

    juce::Array<juce::var> melodyVar;
    melodyVar.ensureStorageAllocated (static_cast<int> (s.melody.size()));
    for (const auto& note : s.melody)
    {
        auto* noteObj = new juce::DynamicObject();
        noteObj->setProperty ("startSample", static_cast<double> (note.startSample));
        noteObj->setProperty ("lengthSamples", static_cast<double> (note.lengthSamples));
        noteObj->setProperty ("midi", note.midi);
        noteObj->setProperty ("cents", note.cents);
        melodyVar.add (juce::var (noteObj));
    }
    obj->setProperty ("melody", melodyVar);

    juce::Array<juce::var> peakArray;
    peakArray.ensureStorageAllocated (static_cast<int> (s.peaks.size()));
    for (float p : s.peaks)
        peakArray.add (juce::var (p));
    obj->setProperty ("peaks", juce::var (peakArray));

    return juce::var (obj);
}

// Song builder (0065): the payload field names are the contract shared with
// WebUI/src/songModel.js — keep them in step.
juce::var songToVar (const Song& song)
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

    juce::Array<juce::var> sections;
    sections.ensureStorageAllocated (static_cast<int> (song.sections.size()));
    for (const auto& section : song.sections)
    {
        auto* sectionObj = new juce::DynamicObject();
        sectionObj->setProperty ("id", section.id);
        sectionObj->setProperty ("name", section.name);
        sectionObj->setProperty ("bars", section.bars);

        juce::Array<juce::var> chords;
        chords.ensureStorageAllocated (static_cast<int> (section.chords.size()));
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
        sectionObj->setProperty ("activeTakeId", section.activeTakeId);

        juce::Array<juce::var> takes;
        for (const auto& take : section.takes)
        {
            auto* takeObj = new juce::DynamicObject();
            takeObj->setProperty ("id", take.id);
            takeObj->setProperty ("file", take.file);
            takeObj->setProperty ("lengthSamples", static_cast<double> (take.lengthSamples));
            takeObj->setProperty ("sampleRate", take.sampleRate);
            takeObj->setProperty ("durationSeconds",
                                  take.sampleRate > 0.0 ? take.lengthSamples / take.sampleRate : 0.0);
            takeObj->setProperty ("bars", take.bars);
            takeObj->setProperty ("recordedBpm", static_cast<double> (take.recordedBpm));
            takeObj->setProperty ("sourceSnippetId", take.sourceSnippetId);
            takeObj->setProperty ("createdAt", take.createdAt.toISO8601 (true));
            takes.add (juce::var (takeObj));
        }
        sectionObj->setProperty ("takes", juce::var (takes));
        sections.add (juce::var (sectionObj));
    }

    obj->setProperty ("sections", juce::var (sections));
    return juce::var (obj);
}

// Parse one song payload. Every value is optional; SongStore::upsert
// sanitises the result, so this only has to be type-safe.
Song songFromVar (const juce::var& value)
{
    Song song;

    const auto* obj = value.getDynamicObject();
    if (obj == nullptr)
        return song;

    song.id = obj->getProperty ("id").toString();
    song.name = obj->getProperty ("name").toString();
    song.keyRoot = static_cast<int> (obj->getProperty ("keyRoot"));
    song.keyScale = obj->getProperty ("keyScale").toString();
    song.bpm = static_cast<float> (static_cast<double> (obj->getProperty ("bpm")));
    song.numerator = static_cast<int> (obj->getProperty ("numerator"));
    song.denominator = static_cast<int> (obj->getProperty ("denominator"));

    if (const auto* sections = obj->getProperty ("sections").getArray())
    {
        for (const auto& sectionValue : *sections)
        {
            const auto* sectionObj = sectionValue.getDynamicObject();
            if (sectionObj == nullptr)
                continue;

            SongSection section;
            section.id = sectionObj->getProperty ("id").toString();
            section.name = sectionObj->getProperty ("name").toString();
            section.bars = static_cast<int> (sectionObj->getProperty ("bars"));
            section.idea = sectionObj->getProperty ("idea").toString();
            section.lyrics = sectionObj->getProperty ("lyrics").toString();
            section.snippetId = static_cast<int> (sectionObj->getProperty ("snippetId"));
            section.recordedBpm = static_cast<float> (static_cast<double> (sectionObj->getProperty ("recordedBpm")));
            section.recordedBars = static_cast<int> (sectionObj->getProperty ("recordedBars"));
            section.activeTakeId = sectionObj->getProperty ("activeTakeId").toString();
            if (const auto* takes = sectionObj->getProperty ("takes").getArray())
            {
                for (const auto& takeValue : *takes)
                {
                    const auto* takeObj = takeValue.getDynamicObject();
                    if (takeObj == nullptr)
                        continue;

                    SongTake take;
                    take.id = takeObj->getProperty ("id").toString();
                    take.file = takeObj->getProperty ("file").toString();
                    take.lengthSamples = static_cast<int64_t> (
                        static_cast<double> (takeObj->getProperty ("lengthSamples")));
                    take.sampleRate = static_cast<double> (takeObj->getProperty ("sampleRate"));
                    take.bars = static_cast<int> (takeObj->getProperty ("bars"));
                    take.recordedBpm = static_cast<float> (
                        static_cast<double> (takeObj->getProperty ("recordedBpm")));
                    take.sourceSnippetId = static_cast<int> (takeObj->getProperty ("sourceSnippetId"));
                    const auto createdAt = takeObj->getProperty ("createdAt").toString();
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
                    chord.bar = static_cast<int> (chordObj->getProperty ("bar"));
                    chord.symbol = chordObj->getProperty ("symbol").toString();
                    chord.name = chordObj->getProperty ("name").toString();
                    section.chords.push_back (std::move (chord));
                }
            }

            song.sections.push_back (std::move (section));
        }
    }

    return song;
}
}

juce::WebBrowserComponent::Options makeWebViewOptions(BluePrinterAudioProcessor& processor,
                                                      const juce::File& distRoot,
                                                      BluePrinterWebViewEditor* owner,
                                                      const juce::var& initialData)
{
    auto options = juce::WebBrowserComponent::Options{}
        .withResourceProvider([distRoot](const juce::String& path) -> std::optional<juce::WebBrowserComponent::Resource>
        {
            if (!distRoot.isDirectory())
                return std::nullopt;

            auto relativePath = path;
            if (relativePath.isEmpty() || relativePath == "/")
                relativePath = "/index.html";

            relativePath = relativePath.fromFirstOccurrenceOf("/", false, false);

            // Never serve anything outside distRoot: reject traversal, absolute
            // paths, Windows drive/UNC syntax and URL-encoded separators/dots
            // before touching the filesystem.
            const bool hasEncodedTraversal = relativePath.containsIgnoreCase("%2e")
                                          || relativePath.containsIgnoreCase("%2f")
                                          || relativePath.containsIgnoreCase("%5c");
            if (relativePath.contains("..")
                || relativePath.contains("\\")
                || relativePath.contains(":")
                || relativePath.startsWith("/")
                || hasEncodedTraversal)
                return std::nullopt;

            auto targetFile = distRoot.getChildFile(relativePath);
            if (!targetFile.isAChildOf(distRoot))
                return std::nullopt;

            if (!targetFile.existsAsFile())
                return std::nullopt;

            juce::MemoryBlock bytes;
            if (!targetFile.loadFileAsData(bytes))
                return std::nullopt;

            std::vector<std::byte> data(static_cast<size_t>(bytes.getSize()));
            std::memcpy(data.data(), bytes.getData(), data.size());

            return juce::WebBrowserComponent::Resource {
                std::move(data),
                getMimeTypeForExtension(targetFile.getFileExtension())
            };
        },
        juce::WebBrowserComponent::getResourceProviderRoot().upToLastOccurrenceOf("/", false, false))
        .withNativeIntegrationEnabled(true)
        .withEventListener(BluePrinterWebViewEditor::frontendSetParameterEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const auto parameterID = obj->getProperty("id").toString();
                const auto value = static_cast<float>(obj->getProperty("value"));

                if (auto* parameter = processor.apvts.getParameter(parameterID))
                    parameter->setValueNotifyingHost(parameter->convertTo0to1(value));
            }
            juce::ignoreUnused (owner);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStartRecordingEvent, [&processor](juce::var)
        {
            processor.startRecording();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStopRecordingEvent, [&processor](juce::var)
        {
            processor.stopRecording();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTakePlaybackEvent, [&processor](juce::var data)
        {
            const bool enabled = data.getDynamicObject() != nullptr
                && (bool) data.getDynamicObject()->getProperty("enabled");
            const auto start = data.hasProperty ("startSample")
                ? static_cast<juce::int64> (data["startSample"]) : -1;
            processor.setTakePlayback (enabled, start);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTakePlaybackPositionEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setTakePlaybackPosition (static_cast<juce::int64> (obj->getProperty ("position")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTakeTrimEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setTakeTrim (static_cast<juce::int64> (obj->getProperty ("startSample")),
                                       static_cast<juce::int64> (obj->getProperty ("endSample")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendTakeUndoEvent, [&processor](juce::var)
        {
            processor.undoTakeOverdub();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTakeOverdubEvent, [&processor](juce::var data)
        {
            const bool enabled = data.getDynamicObject() != nullptr
                && (bool) data.getDynamicObject()->getProperty("enabled");
            processor.setTakeOverdub (enabled);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveTakeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.saveTake (static_cast<int> (obj->getProperty ("id")));
            else
                processor.savePendingTake();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDiscardTakeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.discardTake (static_cast<int> (obj->getProperty ("id")));
            else
                processor.discardPendingTake();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSelectTakeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.selectTake (static_cast<int> (obj->getProperty ("id")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDiscardAllTakesEvent, [&processor](juce::var)
        {
            processor.discardAllTakes();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendAnalyzeTakeMelodyEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.analyzeTakeMelody (static_cast<int> (obj->getProperty ("id")));
            else
                processor.analyzeTakeMelody (0);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMelodyPlaybackEvent, [&processor](juce::var data)
        {
            bool enabled = false;
            int64_t startSample = -1;
            if (auto* obj = data.getDynamicObject())
            {
                enabled = (bool) obj->getProperty ("enabled");
                const auto from = obj->getProperty ("startSample");
                if (! from.isVoid())
                    startSample = static_cast<int64_t> (static_cast<double> (from));
            }
            processor.setMelodyPlayback (enabled, startSample);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendAnalyzeSnippetMelodyEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.analyzeSnippetMelody (static_cast<int> (obj->getProperty ("id")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSnippetMelodyPlaybackEvent, [&processor](juce::var data)
        {
            int id = 0;
            bool enabled = false;
            int64_t startSample = -1;
            if (auto* obj = data.getDynamicObject())
            {
                id = static_cast<int> (obj->getProperty ("id"));
                enabled = (bool) obj->getProperty ("enabled");
                const auto from = obj->getProperty ("startSample");
                if (! from.isVoid())
                    startSample = static_cast<int64_t> (static_cast<double> (from));
            }
            processor.setSnippetMelodyPlayback (id, enabled, startSample);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStartPlaybackEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                int startSample = 0;
                const auto from = obj->getProperty ("startSample");
                if (! from.isVoid())
                    startSample = static_cast<int> (static_cast<double> (from));
                const bool dry = static_cast<bool> (obj->getProperty ("dry"));
                processor.startPlayback (static_cast<int> (obj->getProperty("id")), startSample, dry);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStopPlaybackEvent, [&processor](juce::var)
        {
            processor.stopPlayback();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetPlaybackPositionEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setPlaybackPosition (static_cast<int> (static_cast<double> (obj->getProperty ("position"))));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendUpdateSnippetEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty("id"));
                const auto name = obj->getProperty("name").toString();
                const auto comments = obj->getProperty("comments").toString();
                if (! processor.updateSnippetMeta (id, name, comments))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Failed to update snippet metadata. Library folder may not be set.", "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSnippetColorEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty("id"));
                const auto color = obj->getProperty("color").toString();
                if (! processor.setSnippetColor (id, color))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Failed to set snippet colour. Library folder may not be set.", "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSnippetFavouriteEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty ("id"));
                const bool favourite = static_cast<bool> (obj->getProperty ("favourite"));
                if (! processor.setSnippetFavourite (id, favourite))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Failed to set favourite. Library folder may not be set.", "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSnippetGainEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setSnippetGain (static_cast<int> (obj->getProperty ("id")),
                                          static_cast<float> (obj->getProperty ("gainDb")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendNormalizeSnippetEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.normalizeSnippet (static_cast<int> (obj->getProperty ("id")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSnippetEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty("id"));
                processor.deleteSnippet (id);
            }
            juce::ignoreUnused (owner);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDetectSnippetKeyEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty ("id"));
                processor.detectSnippetKeyAndNotes (id);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveSnippetEvent, [owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty("id"));
                if (owner != nullptr)
                    owner->handleSaveSnippet (data);
                juce::ignoreUnused (id);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveLoopEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->handleSaveLoop();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLoadSnippetIntoLooperEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int id = static_cast<int> (obj->getProperty ("id"));
                juce::String error;
                if (processor.loadSnippetIntoLooper (id, error))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Loaded \"" + processor.getLooperSourceName()
                                                 + "\" into the looper.",
                                                 "ok");
                }
                else if (owner != nullptr)
                {
                    owner->sendNotification (error.isNotEmpty() ? error
                                                                : "Could not load the snippet into the looper.",
                                             "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendExportSnippetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleExportSnippet (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetCaptureStemsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setCaptureStemsEnabled (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendExportStemsEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleExportStems (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSaveDryEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setSaveDryEnabled (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTakeReviewDryEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setTakeReviewDry (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendExportSnippetDryEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleExportSnippetDry (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendExportSongTakeDryEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleExportSongTakeDry (data);
        })
        // Stage Mode & Live Rigs (0071).
        .withEventListener(BluePrinterWebViewEditor::frontendGetLiveStateEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->emitLiveStateToFrontend();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveSelectSceneEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.selectLiveScene (static_cast<int> (obj->getProperty ("index")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveCaptureSceneEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int index = static_cast<int> (obj->getProperty ("index"));
                const auto name = obj->getProperty ("name").toString();
                const float bpm = obj->getProperty ("bpm").isVoid() ? 0.0f : static_cast<float> (static_cast<double> (obj->getProperty ("bpm")));
                const auto clockAction = obj->getProperty ("clockAction").isString() ? obj->getProperty ("clockAction").toString() : juce::String ("keep");
                const int pcCh = obj->getProperty ("drumPcChannel").isVoid() ? 1 : static_cast<int> (obj->getProperty ("drumPcChannel"));
                const int pcProg = obj->getProperty ("drumPcProgram").isVoid() ? -1 : static_cast<int> (obj->getProperty ("drumPcProgram"));
                if (processor.captureLiveScene (index, name, bpm, clockAction, pcCh, pcProg) && owner != nullptr)
                    owner->sendNotification ("Captured Scene " + juce::String (index + 1), "ok");
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveUpdateSceneEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int index = static_cast<int> (obj->getProperty ("index"));
                const auto name = obj->getProperty ("name").toString();
                const float bpm = obj->getProperty ("bpm").isVoid() ? 0.0f : static_cast<float> (static_cast<double> (obj->getProperty ("bpm")));
                const auto clockAction = obj->getProperty ("clockAction").isString() ? obj->getProperty ("clockAction").toString() : juce::String ("keep");
                const int pcCh = obj->getProperty ("drumPcChannel").isVoid() ? 1 : static_cast<int> (obj->getProperty ("drumPcChannel"));
                const int pcProg = obj->getProperty ("drumPcProgram").isVoid() ? -1 : static_cast<int> (obj->getProperty ("drumPcProgram"));
                processor.updateLiveSceneMeta (index, name, bpm, clockAction, pcCh, pcProg);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveDeleteSceneEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteLiveScene (static_cast<int> (obj->getProperty ("index")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveToggleStompboxEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.toggleLiveStompbox (static_cast<int> (obj->getProperty ("index")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveSetStompboxEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                processor.setLiveStompbox (
                    static_cast<int> (obj->getProperty ("index")),
                    obj->getProperty ("label").toString(),
                    obj->getProperty ("target").toString(),
                    obj->getProperty ("chainId").toString(),
                    static_cast<int> (obj->getProperty ("slotIndex")));
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveClearStompboxEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.clearLiveStompbox (static_cast<int> (obj->getProperty ("index")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveSaveRigEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                juce::String outId, outErr;
                if (processor.saveLiveRig (obj->getProperty ("name").toString(),
                                           obj->getProperty ("id").toString(), outId, outErr))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Saved Live Rig \"" + obj->getProperty ("name").toString() + "\"", "ok");
                }
                else if (owner != nullptr)
                {
                    owner->sendNotification ("Could not save Live Rig: " + outErr, "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveLoadRigEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                juce::String outErr;
                if (processor.loadLiveRig (obj->getProperty ("id").toString(), outErr))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Loaded Live Rig", "ok");
                }
                else if (owner != nullptr)
                {
                    owner->sendNotification ("Could not load Live Rig: " + outErr, "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveDeleteRigEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteLiveRig (obj->getProperty ("id").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveMidiLearnStartEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.startMidiLearn (obj->getProperty ("action").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveMidiLearnCancelEvent, [&processor](juce::var)
        {
            processor.cancelMidiLearn();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveMidiClearBindingEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.clearMidiBinding (obj->getProperty ("action").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveNavigateEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.navigateLive (obj->getProperty ("target").toString(),
                                        static_cast<int> (obj->getProperty ("delta")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLiveSelectSongEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setActiveLiveSongIndex (static_cast<int> (obj->getProperty ("index")));
        })
        // Jam Mode (0074).
        .withEventListener(BluePrinterWebViewEditor::frontendGetJamStateEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->emitJamStateToFrontend();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetRunningEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setJamRunning (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamQueuePatternEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamQueuePattern (static_cast<int> (obj->getProperty ("pattern")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamToggleStepEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamToggleStep (static_cast<int> (obj->getProperty ("lane")),
                                         static_cast<int> (obj->getProperty ("pattern")),
                                         static_cast<int> (obj->getProperty ("step")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetStepEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetStep (static_cast<int> (obj->getProperty ("lane")),
                                      static_cast<int> (obj->getProperty ("pattern")),
                                      static_cast<int> (obj->getProperty ("step")),
                                      static_cast<bool> (obj->getProperty ("active")),
                                      static_cast<int> (obj->getProperty ("note")),
                                      obj->hasProperty ("velocity") ? static_cast<int> (obj->getProperty ("velocity")) : 100,
                                      static_cast<bool> (obj->getProperty ("accent")),
                                      obj->hasProperty ("gate") ? static_cast<float> (obj->getProperty ("gate")) : 0.5f);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetPatternLengthEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetPatternLength (static_cast<int> (obj->getProperty ("lane")),
                                               static_cast<int> (obj->getProperty ("pattern")),
                                               static_cast<int> (obj->getProperty ("lengthSteps")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamClearPatternEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamClearPattern (static_cast<int> (obj->getProperty ("lane")),
                                           static_cast<int> (obj->getProperty ("pattern")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamGeneratePatternEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamGeneratePattern (
                    static_cast<int> (obj->getProperty ("lane")),
                    static_cast<int> (obj->getProperty ("pattern")),
                    obj->getProperty ("kind").toString(),
                    obj->hasProperty ("note") ? static_cast<int> (obj->getProperty ("note")) : -1,
                    obj->hasProperty ("pulses") ? static_cast<int> (obj->getProperty ("pulses")) : 5);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetLaneConfigEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetLaneConfig (
                    static_cast<int> (obj->getProperty ("lane")),
                    obj->getProperty ("name").toString(),
                    obj->getProperty ("mode").toString(),
                    obj->getProperty ("targetKind").toString(),
                    obj->getProperty ("targetChainId").toString(),
                    obj->hasProperty ("midiChannel") ? static_cast<int> (obj->getProperty ("midiChannel")) : 1,
                    obj->hasProperty ("defaultNote") ? static_cast<int> (obj->getProperty ("defaultNote")) : 36);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetLaneMutedEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetLaneMuted (static_cast<int> (obj->getProperty ("lane")),
                                           static_cast<bool> (obj->getProperty ("muted")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamPreviewNoteEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamPreviewNote (static_cast<int> (obj->getProperty ("lane")),
                                          static_cast<int> (obj->getProperty ("note")),
                                          obj->hasProperty ("velocity") ? static_cast<int> (obj->getProperty ("velocity")) : 110);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamAddLaneEvent, [&processor](juce::var data)
        {
            const int cloneFrom = (data.isObject() && data.hasProperty ("cloneFrom"))
                ? static_cast<int> (data.getProperty ("cloneFrom", -1)) : -1;
            processor.jamAddLane (cloneFrom);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamRemoveLaneEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamRemoveLane (static_cast<int> (obj->getProperty ("lane")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamTogglePolyNoteEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamTogglePolyNote (
                    static_cast<int> (obj->getProperty ("lane")),
                    static_cast<int> (obj->getProperty ("pattern")),
                    static_cast<int> (obj->getProperty ("step")),
                    static_cast<int> (obj->getProperty ("note")),
                    obj->hasProperty ("lengthSteps") ? static_cast<int> (obj->getProperty ("lengthSteps")) : 1,
                    obj->hasProperty ("velocity") ? static_cast<int> (obj->getProperty ("velocity")) : 100);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetPolyNoteEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetPolyNote (
                    static_cast<int> (obj->getProperty ("lane")),
                    static_cast<int> (obj->getProperty ("pattern")),
                    static_cast<int> (obj->getProperty ("step")),
                    static_cast<int> (obj->getProperty ("note")),
                    obj->hasProperty ("lengthSteps") ? static_cast<int> (obj->getProperty ("lengthSteps")) : 1,
                    obj->hasProperty ("velocity") ? static_cast<int> (obj->getProperty ("velocity")) : 100);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSetRecordLaneEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamSetRecordLane (static_cast<int> (obj->getProperty ("lane")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopRecordEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopRecord (static_cast<int> (obj->getProperty ("lane")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopPlayToggleEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopPlayToggle (static_cast<int> (obj->getProperty ("lane")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopSetBarsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopSetBars (static_cast<int> (obj->getProperty ("lane")),
                                          static_cast<int> (obj->getProperty ("bars")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopSetMutedEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopSetMuted (static_cast<int> (obj->getProperty ("lane")),
                                           static_cast<bool> (obj->getProperty ("muted")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopSetGainDbEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopSetGainDb (static_cast<int> (obj->getProperty ("lane")),
                                            static_cast<float> (obj->getProperty ("gainDb")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoopClearEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.jamLoopClear (static_cast<int> (obj->getProperty ("lane")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamSaveSetEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                juce::String outId, outErr;
                if (processor.saveJamSet (obj->getProperty ("name").toString(),
                                          obj->getProperty ("id").toString(), outId, outErr))
                {
                    if (owner != nullptr)
                        owner->sendNotification ("Saved Jam Set.", "info");
                }
                else if (owner != nullptr && outErr.isNotEmpty())
                {
                    owner->sendNotification (outErr, "error");
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamLoadSetEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                juce::String outErr;
                if (! processor.loadJamSet (obj->getProperty ("id").toString(), outErr)
                    && owner != nullptr && outErr.isNotEmpty())
                    owner->sendNotification (outErr, "error");
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamDeleteSetEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteJamSet (obj->getProperty ("id").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendJamBounceToLibraryEvent, [&processor, owner](juce::var data)
        {
            const juce::String name = data.isObject() ? data.getProperty ("name", "").toString() : juce::String();
            juce::String outErr;
            if (processor.bounceJamToLibrary (name, outErr))
            {
                if (owner != nullptr)
                    owner->sendNotification ("Bounced Jam loops to Library.", "info");
            }
            else if (owner != nullptr && outErr.isNotEmpty())
            {
                owner->sendNotification (outErr, "warning");
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendImportAudioEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->handleImportAudio();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendImportAudioDataEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleImportAudioData (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRevealSnippetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleRevealSnippet (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendChooseFolderEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->handleChooseLibraryFolder();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendOpenFolderEvent, [&processor](juce::var)
        {
            auto folder = juce::File (processor.getLibraryFolder());
            if (folder.isDirectory())
                folder.startAsProcess();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRefreshLibraryEvent, [&processor](juce::var)
        {
            processor.refreshLibraryFromFolder();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendCopyDiagnosticsEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->handleCopyDiagnostics();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendOpenDiagnosticsFolderEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->handleOpenDiagnosticsFolder();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendGetSnippetsEvent, [owner](juce::var)
        {
            // React asks for a fresh snippet snapshot once the page
            // is ready. The processor's constructor loads snippets
            // from disk before the editor exists, so the matching
            // libraryChanged notification has no listener and is
            // lost; this event is the round-trip that delivers them.
            if (owner != nullptr)
                owner->emitLibraryToFrontend();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRenameTagEvent, [&processor](juce::var data)
        {
            // { color, name } — a user name for one of the snippet
            // colour tags; an empty name resets to the built-in label.
            if (auto* obj = data.getDynamicObject())
                processor.setTagName (obj->getProperty ("color").toString(),
                                      obj->getProperty ("name").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendCreateSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                // 0065: the Song tab seeds the ordered linked recordings in
                // the same call; a plain { name } payload still works.
                std::vector<int> ids;
                if (auto* arr = obj->getProperty ("ids").getArray())
                    for (const auto& v : *arr)
                        ids.push_back (static_cast<int> (v));
                processor.createSetlist (obj->getProperty ("name").toString(), ids);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRenameSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.renameSetlist (obj->getProperty ("id").toString(),
                                         obj->getProperty ("name").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteSetlist (obj->getProperty ("id").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendAddSnippetToSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.addSnippetToSetlist (obj->getProperty ("setlistId").toString(),
                                               static_cast<int> (obj->getProperty ("id")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRemoveSnippetFromSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.removeSnippetFromSetlist (obj->getProperty ("setlistId").toString(),
                                                    static_cast<int> (obj->getProperty ("id")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSetlistOrderEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                std::vector<int> ids;
                if (auto* arr = obj->getProperty ("ids").getArray())
                    for (const auto& v : *arr)
                        ids.push_back (static_cast<int> (v));
                processor.setSetlistOrder (obj->getProperty ("id").toString(), ids);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSnippetsColorEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                std::vector<int> ids;
                if (auto* arr = obj->getProperty ("ids").getArray())
                    for (const auto& v : *arr)
                        ids.push_back (static_cast<int> (v));
                processor.setSnippetsColor (ids, obj->getProperty ("color").toString());
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSnippetsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                std::vector<int> ids;
                if (auto* arr = obj->getProperty ("ids").getArray())
                    for (const auto& v : *arr)
                        ids.push_back (static_cast<int> (v));
                processor.deleteSnippets (ids);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendAddSnippetsToSetlistEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                std::vector<int> ids;
                if (auto* arr = obj->getProperty ("ids").getArray())
                    for (const auto& v : *arr)
                        ids.push_back (static_cast<int> (v));
                processor.addSnippetsToSetlist (obj->getProperty ("setlistId").toString(), ids);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveSongEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                if (! processor.saveSong (songFromVar (obj->getProperty ("song"))))
                    if (owner != nullptr)
                        owner->sendNotification ("Could not save the song — a name is required.", "error");
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveSongNowEvent, [&processor, owner](juce::var)
        {
            processor.saveSongNow();
            if (owner != nullptr)
                owner->sendNotification ("Song saved.", "info");
        })        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSongEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteSong (obj->getProperty ("id").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStartSongCaptureEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.startSongCapture (obj->getProperty ("songId").toString(),
                                            obj->getProperty ("sectionId").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStopSongCaptureEvent, [&processor](juce::var)
        {
            processor.stopSongCapture();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendCancelSongCaptureEvent, [&processor](juce::var)
        {
            processor.cancelSongCapture();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetSongTakeActiveEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setSongTakeActive (obj->getProperty ("songId").toString(),
                                             obj->getProperty ("sectionId").toString(),
                                             obj->getProperty ("takeId").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSongTakeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteSongTake (obj->getProperty ("songId").toString(),
                                          obj->getProperty ("sectionId").toString(),
                                          obj->getProperty ("takeId").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendImportSongTakeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.importSongTake (obj->getProperty ("songId").toString(),
                                          obj->getProperty ("sectionId").toString(),
                                          static_cast<int> (obj->getProperty ("snippetId")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteSongSectionEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.deleteSongSection (obj->getProperty ("songId").toString(),
                                             obj->getProperty ("sectionId").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendPlaySongEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const int from = obj->getProperty ("fromSectionIndex").isVoid()
                    ? -1 : static_cast<int> (obj->getProperty ("fromSectionIndex"));
                juce::String error;
                if (! processor.setSongPlaying (true,
                                                obj->getProperty ("songId").toString(),
                                                from,
                                                static_cast<bool> (obj->getProperty ("loopSection")),
                                                &error)
                    && owner != nullptr)
                    owner->sendNotification (error, "error");
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendStopSongEvent, [&processor](juce::var)
        {
            processor.stopSongPlayback();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendExportSongEvent, [owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                if (owner != nullptr)
                    owner->handleExportSong (obj->getProperty ("songId").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendOpenSongFolderEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const auto folder = processor.getSongFolder (obj->getProperty ("songId").toString());
                if (folder.isDirectory())
                    folder.startAsProcess();
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMetronomeEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setMetronomeEnabled (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetBpmEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setBpm (static_cast<float> (obj->getProperty ("bpm")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendTapTempoEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.registerTapTempo (static_cast<juce::int64> (obj->getProperty ("t")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTimeSignatureEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setTimeSignature (static_cast<int> (obj->getProperty ("numerator")),
                                            static_cast<int> (obj->getProperty ("denominator")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetCountInBeatsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setCountInBeats (static_cast<int> (obj->getProperty ("beats")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLoopLevelEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setLoopLevel (static_cast<float> (obj->getProperty ("level")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetDryLevelEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setDryLevel (static_cast<float> (obj->getProperty ("level")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendResetClipEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.resetClip (obj->getProperty ("target").toString());
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetOverdubLevelEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setOverdubLevel (static_cast<float> (obj->getProperty ("level")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClipGuardEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClipGuardEnabled (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClipGuardCeilingEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClipGuardCeilingDb (static_cast<float> (obj->getProperty ("ceilingDb")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickLevelEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClickLevel (static_cast<float> (obj->getProperty ("level")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickOutputEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClickOutputChannelOffset (static_cast<int> (obj->getProperty ("outputOffset")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickParamsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                processor.setClickParams (
                    static_cast<float> (obj->getProperty ("pitch")),
                    static_cast<float> (obj->getProperty ("accentPitch")),
                    static_cast<float> (obj->getProperty ("decay")),
                    static_cast<float> (obj->getProperty ("volume")),
                    static_cast<float> (obj->getProperty ("accentVolume")),
                    static_cast<float> (obj->getProperty ("noise")));
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickSubdivisionEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClickSubdivision (static_cast<int> (obj->getProperty ("subdivision")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickAccentsEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                uint16_t mask = 0;
                if (auto* arr = obj->getProperty ("accents").getArray())
                    for (int i = 0; i < arr->size() && i < 16; ++i)
                        if (static_cast<bool> ((*arr)[i]))
                            mask = static_cast<uint16_t> (mask | (1u << i));
                processor.setClickAccentMask (mask);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMidiClockEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setMidiClockEnabled (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMidiClockOnRecordEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setMidiClockOnRecord (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMidiDeviceEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setMidiOutputDeviceName (obj->getProperty ("device").toString());
         })
        .withEventListener(BluePrinterWebViewEditor::frontendSetClickDuringCaptureEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setClickDuringCapture (static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetPracticeRunningEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setPracticeRunning (static_cast<bool> (obj->getProperty ("enabled")),
                                              static_cast<juce::int64> (obj->getProperty ("startSample")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperRecordingEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperRecording (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperPlayingEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperPlaying (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperLoopingEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperLooping (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperOverdubEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperOverdub (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLoopReverseEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLoopPlaybackReverse (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLoopHalfSpeedEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLoopPlaybackHalfSpeed (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTunerOpenEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setTunerOpen (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTunerReferencePitchEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setTunerReferencePitch (static_cast<float> (obj->getProperty ("pitch"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetTunerMonitorMuteEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setTunerMonitorMute (static_cast<bool> (obj->getProperty ("enabled"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperCountInEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperCountInBeats (static_cast<int> (obj->getProperty ("beats"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLooperLengthBarsEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLooperLengthBars (static_cast<int> (obj->getProperty ("bars"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendSetLoopCropEvent, [&processor](juce::var data)
        { if (auto* obj = data.getDynamicObject()) processor.setLoopCrop (static_cast<int> (obj->getProperty ("startBeats")), static_cast<int> (obj->getProperty ("endBeats"))); })
        .withEventListener(BluePrinterWebViewEditor::frontendClearLoopEvent, [&processor](juce::var)
        { processor.clearLoop(); })
        .withEventListener(BluePrinterWebViewEditor::frontendLoopUndoEvent, [&processor](juce::var)
        { processor.undoLoopLayer(); })
        .withEventListener(BluePrinterWebViewEditor::frontendLoopRedoEvent, [&processor](juce::var)
        { processor.redoLoopLayer(); })
        .withEventListener(BluePrinterWebViewEditor::frontendAddVst3Event, [owner](juce::var data)
        {
            if (owner == nullptr)
                return;

            // The "+ Add plugin…" button sends an empty payload and
            // wants the file picker. The available-plugins list sends
            // { path: "C:\\…\\Foo.vst3" } and wants a direct add.
            // The "chain" field picks the target chain by id; absent
            // means the first chain.
            const auto chain    = getStringProp (data, "chain", owner->defaultChainId());
            const auto path     = getStringProp (data, "path", {});
            const auto pluginId = getStringProp (data, "pluginId", {});
            if (path.isNotEmpty())
                owner->addVst3FromPath (chain, juce::File (path), pluginId);
            else
                owner->pickVst3FileAndAdd (chain);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRemoveVst3Event, [&processor, owner](juce::var data)
        {
            if (data.getDynamicObject() != nullptr)
            {
                const auto chain = getStringProp (data, "chain", owner != nullptr ? owner->defaultChainId() : juce::String());
                const int index = static_cast<int> (data["index"]);
                auto* target = processor.getChainById (chain);
                if (target == nullptr)
                    return;
                if (owner != nullptr)
                    owner->closeVst3Editor (chain, index, false);
                target->removePlugin (index);
                if (owner != nullptr)
                    owner->emitVst3ChainSnapshot();
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendMoveVst3Event, [&processor, owner](juce::var data)
        {
            if (data.getDynamicObject() != nullptr)
            {
                const auto chain = getStringProp (data, "chain", owner != nullptr ? owner->defaultChainId() : juce::String());
                const int from = static_cast<int> (data["from"]);
                const int to   = static_cast<int> (data["to"]);
                auto* target = processor.getChainById (chain);
                if (target == nullptr)
                    return;
                if (target->movePlugin (from, to) && owner != nullptr)
                {
                    // The slots behind the moved one shifted index, so
                    // any open editor window keyed by the old index is
                    // now looking at the wrong plugin. Re-key the map
                    // by matching the window's plugin path against
                    // the chain before the snapshot goes out.
                    owner->rekeyVst3EditorWindows();
                    owner->emitVst3ChainSnapshot();
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetVst3BypassEvent, [&processor, owner](juce::var data)
        {
            if (data.getDynamicObject() != nullptr)
            {
                const auto chain = getStringProp (data, "chain", owner != nullptr ? owner->defaultChainId() : juce::String());
                const int index = static_cast<int> (data["index"]);
                const bool bypass = static_cast<bool> (data["bypassed"]);
                auto* target = processor.getChainById (chain);
                if (target == nullptr)
                    return;
                target->setBypass (index, bypass);
                if (owner != nullptr)
                    owner->emitVst3ChainSnapshot();
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetVst3MidiPassEvent, [&processor](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
                processor.setChainWantsMidi (obj->getProperty ("chain").toString(),
                                             static_cast<bool> (obj->getProperty ("enabled")));
        })
        .withEventListener(BluePrinterWebViewEditor::frontendOpenVst3EditorEvent, [owner](juce::var data)
        {
            if (data.getDynamicObject() != nullptr && owner != nullptr)
            {
                const auto chain = getStringProp (data, "chain", owner->defaultChainId());
                const int index = static_cast<int> (data["index"]);
                owner->openVst3Editor (chain, index);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendCloseVst3EditorEvent, [owner](juce::var data)
        {
            if (data.getDynamicObject() != nullptr && owner != nullptr)
            {
                const auto chain = getStringProp (data, "chain", owner->defaultChainId());
                const int index = static_cast<int> (data["index"]);
                owner->closeVst3Editor (chain, index, true);
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendAddChainEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleAddChain (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRemoveChainEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleRemoveChain (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRenameChainEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleRenameChain (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainInputsEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainInputs (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainOutputEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainOutput (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainRecordEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainRecord (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainVolumeEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainVolume (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainMuteEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainMute (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainMonitorSoloEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainMonitorSolo (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainMonitorMuteEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainMonitorMute (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetChainMidiChannelsEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetChainMidiChannels (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSaveChainPresetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSaveChainPreset (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendLoadChainPresetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleLoadChainPreset (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendRenameChainPresetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleRenameChainPreset (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendDeleteChainPresetEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleDeleteChainPreset (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendResizeEditorEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleResizeEditor (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendSetMaximisedEvent, [owner](juce::var data)
        {
            if (owner != nullptr)
                owner->handleSetMaximised (data);
        })
        .withEventListener(BluePrinterWebViewEditor::frontendScanVst3FolderEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->scanDefaultVst3Folder();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendGetVst3ChainEvent, [owner](juce::var)
        {
            if (owner != nullptr)
                owner->emitVst3ChainSnapshot();
        })
        .withEventListener(BluePrinterWebViewEditor::frontendBlockVst3PluginEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const auto path = obj->getProperty("path").toString();
                if (path.isNotEmpty())
                {
                    processor.getVst3Library().addToBlocklist (juce::File (path));
                    processor.persistPluginChain();
                    if (owner != nullptr)
                        owner->emitVst3ChainSnapshot();
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendUnblockVst3PluginEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const auto path = obj->getProperty("path").toString();
                if (path.isNotEmpty())
                {
                    processor.getVst3Library().removeFromBlocklist (juce::File (path));
                    processor.persistPluginChain();
                    if (owner != nullptr)
                        owner->emitVst3ChainSnapshot();
                }
            }
        })
        .withEventListener(BluePrinterWebViewEditor::frontendClearPluginQuarantineEvent, [&processor, owner](juce::var data)
        {
            if (auto* obj = data.getDynamicObject())
            {
                const auto file = obj->getProperty ("file").toString();
                if (file.isNotEmpty())
                {
                    processor.clearPluginQuarantineForFile (file);
                    if (owner != nullptr)
                        owner->emitVst3ChainSnapshot();
                }
            }
        })
        .withInitialisationData("parameters", initialData)
        .withInitialisationData("snippets", owner->makeSnippetsSnapshot())
        .withInitialisationData("tagNames", owner->makeTagNamesSnapshot())
        .withInitialisationData("setlists", owner->makeSetlistsSnapshot())
        .withInitialisationData("songs", owner->makeSongsSnapshot())
        .withInitialisationData("transport", owner->makeTransportSnapshot());

   #if JUCE_WINDOWS
    // WebView2 is the Windows backend. Its user-data cache lives in the
    // local app data dir, and the local JUCE patch adds
    // withAdditionalBrowserArguments (--allow-no-sandbox-job --disable-gpu).
    // macOS (WKWebView) and Linux (WebKitGTK) use JUCE's default backend and
    // need no extra options.
    auto userDataFolder = juce::File::getSpecialLocation (juce::File::windowsLocalAppData)
                              .getChildFile ("Retrokielto")
                              .getChildFile ("BluePrinter")
                              .getChildFile ("WebView2Cache");
    userDataFolder.createDirectory();
    options = options.withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
                     .withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2{}
                                                  .withUserDataFolder (userDataFolder)
                                                  .withStatusBarDisabled()
                                                  .withBackgroundColour (juce::Colour (0xff161615))
                                                  .withAdditionalBrowserArguments (juce::String::fromUTF8 ("--allow-no-sandbox-job --disable-gpu")));
   #endif

    return options;
}

BluePrinterWebViewEditor::BluePrinterWebViewEditor(BluePrinterAudioProcessor& p)
    : AudioProcessorEditor(&p)
    , audioProcessor(p)
    , webView(makeWebViewOptions(p, getWebUiDistRoot(), this, makeParameterSnapshot()))
{
    audioProcessor.restoreSavedPluginChains();

    // The WebView stays hidden until its page has loaded, so the native
    // startup splash below covers the WebView2 cold-start gap (Edge
    // process spawn + bundle load) instead of showing a blank window.
    addChildComponent (webView);
    webView.setVisible (false);
    webView.onPageFinishedLoading = [safe = juce::Component::SafePointer<BluePrinterWebViewEditor> (this)]
    {
        if (safe != nullptr)
            safe->revealWebView();
    };

    // When a chain slot is removed (e.g. user removed the plugin), close
    // any open native editor for it so we don't leak a window with a
    // dangling plugin pointer. With dynamic chains the binding is
    // (re)established every time the chain list changes; see
    // refreshChainEditorBindings.
    refreshChainEditorBindings();

    // The processor installs its own pluginChain.onChanged hook (which
    // persists state) and notifies us via the Listener::pluginChainChanged
    // callback below. So we don't wire onChanged here — the listener
    // override sets chainUpdatePending, which the 30 Hz timerCallback
    // flushes (coalesced chain snapshots).

    // Push the initial chain snapshot so the UI doesn't sit empty until
    // the user makes a change. Also push the default VST3 folder so the
    // header can show it. The snapshot is flushed by the first timer
    // tick (the async update below doesn't handle the chain flag).
    chainUpdatePending.store (true, std::memory_order_release);
    triggerAsyncUpdate();

    fallbackLabel.setJustificationType(juce::Justification::centred);
    fallbackLabel.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    fallbackLabel.setText("BluePrinter Web UI not found. Run: npm install && npm run build in WebUI.",
                          juce::dontSendNotification);
    addAndMakeVisible(fallbackLabel);

    // Support probe: a cheap options object (backend + writable userDataFolder
    // on Windows so probing from a read-only C:\Program Files install succeeds).
    juce::WebBrowserComponent::Options probeOptions;
   #if JUCE_WINDOWS
    auto probeUserDataFolder = juce::File::getSpecialLocation (juce::File::windowsLocalAppData)
                                   .getChildFile ("Retrokielto")
                                   .getChildFile ("BluePrinter")
                                   .getChildFile ("WebView2Cache");
    probeUserDataFolder.createDirectory();
    probeOptions = probeOptions
        .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
        .withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2{}
                                     .withUserDataFolder (probeUserDataFolder)
                                     .withAdditionalBrowserArguments (
                                         juce::String::fromUTF8 ("--allow-no-sandbox-job --disable-gpu")));
   #endif
    if (! juce::WebBrowserComponent::areOptionsSupported (probeOptions))
    {
        webView.setVisible(false);
        fallbackLabel.setText("WebView2 backend is not available on this system. Install Microsoft Edge WebView2 Runtime.",
                              juce::dontSendNotification);
        setSize(960, 640);
        return;
    }

    const auto url = resolveWebUiUrl();
    if (url.isNotEmpty())
    {
        // Arm the native splash: it paints until pageFinishedLoading (or the
        // timer's fallback deadline) reveals the WebView.
        webViewRequested = true;
        webViewRevealDeadline = juce::Time::currentTimeMillis() + 4000;
        webView.goToURL(url);
        fallbackLabel.setVisible(false);
    }
    else
    {
        webView.setVisible(false);
        fallbackLabel.setVisible(true);
    }

    audioProcessor.apvts.addParameterListener(paramGain, this);
    audioProcessor.apvts.addParameterListener(paramOutput, this);
    audioProcessor.addListener (this);

    startTimerHz (audioProcessor.transportTimerHz);

    // Keep setResizable(false, false) here: JUCE's StandaloneFilterWindow
    // calls `setResizable(editor->isResizable(), false)` AFTER `updateContent()`
    // has already attached WebView2 to the HWND. Switching from false -> true
    // there calls recreateDesktopWindow(), destroying the HWND and leaving a
    // blank white WebView2 surface. Resizing uses the HTML corner grip
    // (ResizeHandle.jsx) and maximising uses the title-bar Maximise button
    // (DocumentWindow::allButtons -> setFullScreen(), which never recreates
    // the HWND).
    setResizeLimits (minDesignWidth, minDesignHeight, maxDesignWidth, maxDesignHeight);
    if (auto* constrainer = getConstrainer())
        constrainer->setFixedAspectRatio (designAspect);
    setResizable (false, false);

    auto savedWidth = audioProcessor.getSavedEditorWidth();
    if (savedWidth <= 0)
        savedWidth = designWidth;
    savedWidth = juce::jlimit (minDesignWidth, maxDesignWidth, savedWidth);
    const auto savedHeight = juce::roundToInt (static_cast<double> (savedWidth) / designAspect);
    setSize (savedWidth, savedHeight);

    if (webViewRequested && juce::JUCEApplicationBase::isStandaloneApp())
    {
        splashRestoreWidth  = savedWidth;
        splashRestoreHeight = savedHeight;
        splashWindowMinExitMs = juce::Time::currentTimeMillis() + 950;
        splashWindowArmed = true;
    }
}

BluePrinterWebViewEditor::~BluePrinterWebViewEditor()
{
    // Expire any in-flight scan callbacks before tearing other state
    // down. Vst3Library::describeVst3FileAsync captures a weak_ptr<int> to
    // aliveToken; resetting the token here invalidates that weak_ptr
    // and turns the callback into a no-op even if its timer fires
    // after this destructor returns. Set the disposed flag for the
    // same reason — the callback checks both before touching the
    // editor.
    aliveToken.reset();
    disposed.store (true, std::memory_order_release);

    // Persist the final window size in case the app is closed before the
    // debounce fired. Never persist the maximised bounds — keep the size
    // the window will return to on the next launch.
    if (maximised && preMaximiseEditorWidth > 0 && preMaximiseEditorHeight > 0)
        audioProcessor.saveEditorSize (preMaximiseEditorWidth, preMaximiseEditorHeight);

    flushEditorSizePersist();

    cancelPendingUpdate();
    stopTimer();
    activeScan.reset();
    audioProcessor.apvts.removeParameterListener(paramGain, this);
    audioProcessor.apvts.removeParameterListener(paramOutput, this);
    audioProcessor.removeListener (this);

    // Closing the editor must not leave a rehearsal click running (0066).
    // Called after removeListener so the notify can't re-enter this object.
    audioProcessor.setPracticeRunning (false);

    // Drop the per-chain slot-removal bindings as well: they capture `this`,
    // and the chains outlive the editor (a DAW can destroy the editor while
    // the processor keeps running, and a later restore, preset load or chain
    // removal still fires them). Only this editor ever sets them.
    for (auto& chain : audioProcessor.getChains())
        chain->onSlotRemoved = nullptr;

    closeAllVst3Editors();
    titleBarMaximiseButton.reset();
}

void BluePrinterWebViewEditor::paint(juce::Graphics& g)
{
    if (webViewRequested && ! webViewRevealed)
    {
        drawStartupSplash (g);
        return;
    }

    g.fillAll(juce::Colours::black);
}

void BluePrinterWebViewEditor::revealWebView()
{
    if (webViewRevealed || ! webViewRequested)
        return;

    webViewRevealed = true;
    webView.setVisible (true);

    // Snapshots emitted while the page was hidden were dropped
    // (emitEventIfBrowserIsVisible). Flag a fresh chain snapshot so the next
    // timer tick pushes it now that the WebView is visible — letting the UI
    // (and the splash's restore gate) proceed even if the frontend's own
    // request raced the reveal.
    chainUpdatePending.store (true, std::memory_order_release);
    repaint();
}

// Native startup splash, matching the React SplashScreen's framed Studio Boot
// Plate in Studio Dark Mode (charcoal, 1px frame, 4-color Swiss/Braun zone
// stripe, cobalt progress sweep). Paints while WebView2 cold-starts.
void BluePrinterWebViewEditor::drawStartupSplash (juce::Graphics& g)
{
    const auto paper   = juce::Colour (0xff161615);
    const auto panel   = juce::Colour (0xff1d1d1b);
    const auto ink     = juce::Colour (0xfff3f1eb);
    const auto ink3    = juce::Colour (0xff9a988e);
    const auto lineSft = juce::Colour (0xff2f2f2b);
    const auto frame   = juce::Colour (0xff3a3a34);
    const auto cobalt  = juce::Colour (0xff3b6dff);
    const auto crimson = juce::Colour (0xffef4444);
    const auto teal    = juce::Colour (0xff14b8a6);
    const auto ochre   = juce::Colour (0xfff59e0b);

    const auto bounds = getLocalBounds().toFloat();
    g.fillAll (paper);

    const bool compactPopup = bounds.getWidth() <= 540.0f;
    auto card = compactPopup
        ? bounds
        : juce::Rectangle<float> (0.0f, 0.0f,
                                  juce::jmin (500.0f, bounds.getWidth() - 48.0f),
                                  juce::jmin (236.0f, bounds.getHeight() - 48.0f))
              .withCentre (bounds.getCentre());

    if (! compactPopup)
    {
        g.setColour (juce::Colour (0xff0a0a09));
        g.fillRect (card.translated (4.0f, 4.0f));
    }

    g.setColour (panel);
    g.fillRect (card);

    // 4-color Swiss/Braun top zone stripe (Cobalt, Crimson, Teal, Ochre).
    auto zoneBar = card.removeFromTop (4.0f);
    const float w = zoneBar.getWidth();
    const float wCobalt  = w * (2.0f / 5.4f);
    const float wCrimson = w * (1.2f / 5.4f);
    const float wTeal    = w * (1.2f / 5.4f);
    g.setColour (cobalt);
    g.fillRect (zoneBar.removeFromLeft (wCobalt));
    g.setColour (crimson);
    g.fillRect (zoneBar.removeFromLeft (wCrimson));
    g.setColour (teal);
    g.fillRect (zoneBar.removeFromLeft (wTeal));
    g.setColour (ochre);
    g.fillRect (zoneBar);

    g.setColour (lineSft);
    g.fillRect (card.removeFromTop (1.0f));

    // Header band: BLUEPRINTER left, TAKE · LOOP · SONG right.
    auto header = card.removeFromTop (46.0f);
    g.setColour (paper);
    g.fillRect (header);
    auto headerInner = header.reduced (20.0f, 0.0f);
    g.setColour (ink);
    g.setFont (juce::Font (juce::FontOptions (15.0f).withStyle ("Bold")));
    g.drawText ("BLUEPRINTER", headerInner, juce::Justification::centredLeft, false);
    g.setColour (ink3);
    g.setFont (juce::Font (juce::FontOptions (10.5f).withStyle ("Bold")));
    g.drawText (juce::String::fromUTF8 ("TAKE  \xc2\xb7  LOOP  \xc2\xb7  SONG"),
                headerInner, juce::Justification::centredRight, false);

    g.setColour (lineSft);
    g.fillRect (card.removeFromTop (1.0f));

    // Footer band (bottom 54px): 8px bordered progress bar + mono meta labels.
    auto footer = card.removeFromBottom (54.0f);
    g.setColour (lineSft);
    g.fillRect (card.removeFromBottom (1.0f));

    g.setColour (paper);
    g.fillRect (footer);
    auto footerInner = footer.reduced (20.0f, 12.0f);
    auto rule = footerInner.removeFromTop (8.0f);
    g.setColour (panel);
    g.fillRect (rule);
    g.setColour (frame);
    g.drawRect (rule, 1.0f);

    auto track = rule.reduced (1.0f);
    g.saveState();
    g.reduceClipRegion (track.toNearestInt());
    const float inkWidth = track.getWidth() * 0.36f;
    const float x = track.getX() + (track.getWidth() + inkWidth) * splashPhase - inkWidth;
    g.setColour (cobalt);
    g.fillRect (juce::Rectangle<float> (x, track.getY(), inkWidth, track.getHeight()));
    g.restoreState();

    footerInner.removeFromTop (6.0f);
    g.setColour (ink3);
    g.setFont (juce::Font (juce::FontOptions (10.5f).withStyle ("Bold")));
    g.drawText ("INITIALIZING", footerInner, juce::Justification::centredLeft, false);
    g.drawText ("CONNECTING...", footerInner, juce::Justification::centredRight, false);

    // Body: STARTING BLUEPRINTER + INITIALIZING AUDIO ENGINE.
    auto body = card.reduced (20.0f, 14.0f);
    g.setColour (ink);
    g.setFont (juce::Font (juce::FontOptions (22.0f).withStyle ("Bold")));
    g.drawText ("STARTING BLUEPRINTER", body.removeFromTop (30.0f),
                juce::Justification::centredLeft, false);
    body.removeFromTop (4.0f);
    g.setColour (ink3);
    g.setFont (juce::Font (juce::FontOptions (11.5f).withStyle ("Bold")));
    g.drawText ("INITIALIZING AUDIO ENGINE", body.removeFromTop (18.0f),
                juce::Justification::centredLeft, false);

    // Outer 1px frame over the whole boot plate.
    const auto outerFrame = compactPopup
        ? bounds
        : juce::Rectangle<float> (0.0f, 0.0f,
                                  juce::jmin (500.0f, bounds.getWidth() - 48.0f),
                                  juce::jmin (236.0f, bounds.getHeight() - 48.0f))
              .withCentre (bounds.getCentre());
    g.setColour (frame);
    g.drawRect (outerFrame, 1.0f);
}

void BluePrinterWebViewEditor::enterSplashWindowMode()
{
    if (! splashWindowArmed || splashWindowMode)
        return;

    auto* window = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent());
    if (window == nullptr)
        return;

    splashWindowArmed = false;
    savedTitleBarHeight = window->getTitleBarHeight();

    auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto* display = displays.getDisplayForRect (window->getScreenBounds());
    if (display == nullptr)
        display = displays.getPrimaryDisplay();

    constexpr int splashW = 500;
    constexpr int splashH = 264;

    if (auto* c = getConstrainer())
    {
        c->setSizeLimits (splashW, splashH, 100000, 100000);
        c->setFixedAspectRatio (0.0);
    }
    if (auto* wc = window->getConstrainer())
    {
        wc->setSizeLimits (splashW, splashH, 100000, 100000);
        wc->setFixedAspectRatio (0.0);
    }

    // Collapse JUCE's title bar without calling setUsingNativeTitleBar() or
    // setResizable(): both recreate the Win32 HWND, which orphans WebView2.
    applyingWindowLayout = true;
    window->setTitleBarHeight (0);
    setSize (splashW, splashH);
    window->setContentComponentSize (splashW, splashH);
    if (display != nullptr)
    {
        const auto area = display->userArea;
        window->setTopLeftPosition (area.getCentreX() - window->getWidth() / 2,
                                    area.getCentreY() - window->getHeight() / 2);
    }
    applyingWindowLayout = false;
    editorSizePersistPending = false;
    splashWindowMode = true;
}

void BluePrinterWebViewEditor::exitSplashWindowMode()
{
    if (! splashWindowMode)
        return;

    splashWindowMode = false;
    auto* window = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent());
    if (window == nullptr)
        return;

    auto& displays = juce::Desktop::getInstance().getDisplays();
    const auto* display = displays.getDisplayForRect (window->getScreenBounds());
    if (display == nullptr)
        display = displays.getPrimaryDisplay();

    applyingWindowLayout = true;
    window->setTitleBarHeight (savedTitleBarHeight > 0 ? savedTitleBarHeight : 26);
    // NEVER call window->setTitleBarButtonsRequired() here: it calls
    // lookAndFeelChanged() -> ResizableWindow::lookAndFeelChanged() ->
    // setResizable() -> recreateDesktopWindow(), which destroys the Win32 HWND
    // and kills WebView2! Instead, mount a JUCE maximise button directly onto
    // the DocumentWindow title bar.
    if (titleBarMaximiseButton == nullptr)
    {
        titleBarMaximiseButton = std::make_unique<TitleBarMaximiseButton> (
            window->getCloseButton(), window->getMinimiseButton());
        titleBarMaximiseButton->setTooltip ("Maximise");
        titleBarMaximiseButton->setToggleState (maximised, juce::dontSendNotification);
        titleBarMaximiseButton->onClick = [safe = juce::Component::SafePointer<BluePrinterWebViewEditor> (this)]
        {
            if (safe != nullptr)
                safe->setWindowMaximised (! safe->maximised);
        };
        static_cast<juce::Component*> (window)->addAndMakeVisible (titleBarMaximiseButton.get());
    }
    relaxEditorSizeLimits();
    if (auto* wc = window->getConstrainer())
    {
        wc->setSizeLimits (minDesignWidth, minDesignHeight, 100000, 100000);
        wc->setFixedAspectRatio (0.0);
    }
    setSize (splashRestoreWidth, splashRestoreHeight);
    window->setContentComponentSize (splashRestoreWidth, splashRestoreHeight);
    if (display != nullptr)
    {
        const auto area = display->userArea;
        const int x = juce::jlimit (area.getX(),
                                    juce::jmax (area.getX(), area.getRight() - window->getWidth()),
                                    area.getCentreX() - window->getWidth() / 2);
        const int y = juce::jlimit (area.getY(),
                                    juce::jmax (area.getY(), area.getBottom() - window->getHeight()),
                                    area.getCentreY() - window->getHeight() / 2);
        window->setTopLeftPosition (x, y);
    }
    webView.setBounds (getLocalBounds());
    layoutTitleBarMaximiseButton();
    applyingWindowLayout = false;
    editorSizePersistPending = false;
}

void BluePrinterWebViewEditor::layoutTitleBarMaximiseButton()
{
    if (titleBarMaximiseButton == nullptr)
        return;

    auto* window = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent());
    if (window == nullptr)
        return;

    const int tbHeight = window->getTitleBarHeight();
    titleBarMaximiseButton->setVisible (tbHeight > 0);
    if (tbHeight <= 0)
        return;

    if (auto* btn = dynamic_cast<TitleBarMaximiseButton*> (titleBarMaximiseButton.get()))
        btn->syncToAnchor();
}

void BluePrinterWebViewEditor::resized()
{
    webView.setBounds(getLocalBounds());
    fallbackLabel.setBounds(getLocalBounds().reduced(20));
    layoutTitleBarMaximiseButton();

    // Arm the debounced persist of the (aspect-locked) window size. While
    // maximised (or applying the maximise/restore layout) the bounds are
    // transient: committing them would make the next launch open at the
    // full screen size.
    const auto* topWindow = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent());
    const bool nativeMaximised = (topWindow != nullptr && topWindow->isFullScreen());
    if (! splashWindowMode && ! maximised && ! nativeMaximised && ! applyingWindowLayout && getWidth() > 0 && getHeight() > 0)
    {
        pendingEditorWidth  = getWidth();
        pendingEditorHeight = getHeight();
        editorSizePersistPending = true;
        editorSizePersistDeadline = juce::Time::currentTimeMillis() + 400;
    }
}

void BluePrinterWebViewEditor::flushEditorSizePersist()
{
    if (! editorSizePersistPending)
        return;

    editorSizePersistPending = false;
    if (maximised)
        return;

    if (pendingEditorWidth > 0 && pendingEditorHeight > 0)
        audioProcessor.saveEditorSize (pendingEditorWidth, pendingEditorHeight);
}

juce::String BluePrinterWebViewEditor::resolveWebUiUrl() const
{
   #if JUCE_DEBUG
    // Debug-only developer override: point the WebView at a Vite dev
    // server. Never compiled into a release build, where an environment
    // variable must not be able to redirect the UI to an arbitrary URL.
    auto overrideUrl = juce::SystemStats::getEnvironmentVariable("BLUEPRINTER_WEB_UI_URL", {});
    if (overrideUrl.isNotEmpty())
        return overrideUrl;
   #endif

    auto distRoot = getWebUiDistRoot();
    if (distRoot.isDirectory())
        return juce::WebBrowserComponent::getResourceProviderRoot();

    return {};
}

juce::File BluePrinterWebViewEditor::getWebUiDistRoot() const
{
    auto localIndex = findLocalWebUiDistIndex();
    if (localIndex.existsAsFile())
        return localIndex.getParentDirectory();

    return {};
}

void BluePrinterWebViewEditor::parameterChanged(const juce::String& parameterID, float newValue)
{
    juce::ignoreUnused(newValue);

    if (parameterID != paramGain && parameterID != paramOutput)
        return;

    parameterUpdatePending.store(true, std::memory_order_release);
    triggerAsyncUpdate();
}

void BluePrinterWebViewEditor::handleAsyncUpdate()
{
    if (parameterUpdatePending.exchange(false, std::memory_order_acq_rel))
        emitParameterSnapshotToFrontend();
    if (libraryUpdatePending.exchange(false, std::memory_order_acq_rel))
        emitLibraryToFrontend();
    if (transportUpdatePending.exchange(false, std::memory_order_acq_rel))
        emitTransportToFrontend();
    if (liveStateUpdatePending.exchange(false, std::memory_order_acq_rel))
        emitLiveStateToFrontend();
    // The chain snapshot flag is flushed from timerCallback instead so
    // rapid chain mutations coalesce into one snapshot per timer tick.
}

void BluePrinterWebViewEditor::timerCallback()
{
    // Standalone borderless splash popup lifecycle: enter on the first tick
    // once attached to the top-level DocumentWindow, and restore full chrome
    // + saved size as soon as the WebView is ready and plugin restore finishes.
    if (splashWindowArmed)
        enterSplashWindowMode();

    // Native startup splash: animate the ink sweep, and reveal the WebView
    // on the fallback deadline if the page never reported load (so a load
    // failure can't strand the splash forever).
    if (webViewRequested && ! webViewRevealed)
    {
        splashPhase += 0.04f;
        if (splashPhase >= 1.0f)
            splashPhase -= 1.0f;
        repaint();

        if (juce::Time::currentTimeMillis() >= webViewRevealDeadline)
            revealWebView();
    }

    if (splashWindowMode && webViewRevealed
        && ! audioProcessor.isChainRestoreInProgress()
        && juce::Time::currentTimeMillis() >= splashWindowMinExitMs)
    {
        exitSplashWindowMode();
    }

    // Throttled push: always push transport so the meter / timecode moves.
    emitTransportToFrontend();

    // The take stack evicted its oldest take (the 8-take / 256 MB bound).
    if (audioProcessor.consumeTakesDropped() > 0)
        sendNotification ("Take limit reached — the oldest take was dropped.", "info");

    // Plugin delay compensation (0046): a source exceeded the 500 ms cap and
    // was clamped. The audio thread raises the flag once per session; reuse
    // the existing toast channel (no new bridge event).
    if (audioProcessor.consumeLatencyCapWarning())
        sendNotification ("Plugin latency exceeds 500 ms — delay compensation clamped.",
                          "warning");

    // Coalesced chain snapshot. Full snapshots are expensive (they
    // serialize every plugin's state), so bursts of chain mutations
    // (e.g. dragging a volume knob or clicking MIDI channel chips) are
    // batched into at most one snapshot per 30 Hz tick.
    //
    // Also re-emit when the audio bus width changes: the device can
    // reconfigure at runtime (standalone Audio/MIDI Settings), which
    // changes getTotalNumInputChannels() with no chain mutation, and the
    // per-chain input chips must follow it.
    const int currentInputChannels = audioProcessor.getTotalNumInputChannels();
    const int currentOutputChannels = audioProcessor.getTotalNumOutputChannels();
    if (currentInputChannels != lastInputChannels || currentOutputChannels != lastOutputChannels)
        chainUpdatePending.store (true, std::memory_order_release);
    lastInputChannels = currentInputChannels;
    lastOutputChannels = currentOutputChannels;

    if (chainUpdatePending.exchange(false, std::memory_order_acq_rel))
        emitVst3ChainSnapshot();

    if (jamStateUpdatePending.exchange (false, std::memory_order_acq_rel)
        || audioProcessor.isJamRunning())
        emitJamStateToFrontend();

    // Drive the VST3 scan one file at a time on the message thread so
    // the VST3 module is only touched from the right thread.
    if (activeScan != nullptr)
        runScanStep();

    // Persist the window size once a resize has settled.
    if (editorSizePersistPending
        && juce::Time::currentTimeMillis() >= editorSizePersistDeadline)
        flushEditorSizePersist();
}

void BluePrinterWebViewEditor::libraryChanged()
{
    libraryUpdatePending.store(true, std::memory_order_release);
    triggerAsyncUpdate();
}

void BluePrinterWebViewEditor::transportChanged()
{
    transportUpdatePending.store(true, std::memory_order_release);
    triggerAsyncUpdate();
}

void BluePrinterWebViewEditor::pluginChainChanged()
{
    // The chain list may have grown or shrunk; keep the slot-removal
    // bindings in sync so open plugin windows always close.
    refreshChainEditorBindings();
    // No triggerAsyncUpdate: the 30 Hz timerCallback flushes this flag
    // so bursts of chain mutations coalesce into one snapshot.
    chainUpdatePending.store(true, std::memory_order_release);
}

void BluePrinterWebViewEditor::liveStateChanged()
{
    liveStateUpdatePending.store (true, std::memory_order_release);
    triggerAsyncUpdate();
}

void BluePrinterWebViewEditor::emitLiveStateToFrontend()
{
    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendLiveStateEvent),
                                         audioProcessor.getLiveStateSnapshot());
}

void BluePrinterWebViewEditor::jamStateChanged()
{
    jamStateUpdatePending.store (true, std::memory_order_release);
}

void BluePrinterWebViewEditor::emitJamStateToFrontend()
{
    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendJamStateEvent),
                                         audioProcessor.getJamStateSnapshot());
}

void BluePrinterWebViewEditor::emitParameterSnapshotToFrontend()
{
    webView.emitEventIfBrowserIsVisible(juce::Identifier(backendParametersEvent), makeParameterSnapshot());
}

void BluePrinterWebViewEditor::emitTransportToFrontend()
{
    webView.emitEventIfBrowserIsVisible(juce::Identifier(backendTransportEvent), makeTransportSnapshot());
}

void BluePrinterWebViewEditor::emitLibraryToFrontend()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("libraryFolder", audioProcessor.getLibraryFolder());
    obj->setProperty ("lastSaveError", audioProcessor.getLastSaveError());
    obj->setProperty ("snippets", makeSnippetsSnapshot());
    obj->setProperty ("tagNames", makeTagNamesSnapshot());
    obj->setProperty ("setlists", makeSetlistsSnapshot());
    obj->setProperty ("songs", makeSongsSnapshot());
    webView.emitEventIfBrowserIsVisible(juce::Identifier(backendSnippetsEvent), juce::var (obj));
}

juce::var BluePrinterWebViewEditor::makeParameterSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("input",  audioProcessor.apvts.getRawParameterValue(paramGain)->load());
    obj->setProperty("output", audioProcessor.apvts.getRawParameterValue(paramOutput)->load());
    return juce::var(obj);
}

juce::var BluePrinterWebViewEditor::makeSnippetsSnapshot() const
{
    auto snippets = audioProcessor.getLibrary().snapshot();
    juce::Array<juce::var> arr;
    arr.ensureStorageAllocated (static_cast<int> (snippets.size()));
    for (auto& s : snippets)
        arr.add (snippetToVar (*s, audioProcessor.isSnippetMelodyAnalysing (s->id)));
    return juce::var (arr);
}

juce::var BluePrinterWebViewEditor::makeTagNamesSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    for (const auto& entry : audioProcessor.getTagNames())
        obj->setProperty (entry.first, entry.second);
    return juce::var (obj);
}

juce::var BluePrinterWebViewEditor::makeSetlistsSnapshot() const
{
    juce::Array<juce::var> arr;
    for (const auto& setlist : audioProcessor.getSetlists())
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("id", setlist.id);
        obj->setProperty ("name", setlist.name);

        juce::Array<juce::var> ids;
        ids.ensureStorageAllocated (static_cast<int> (setlist.snippetIds.size()));
        for (int snippetId : setlist.snippetIds)
            ids.add (snippetId);
        obj->setProperty ("ids", juce::var (ids));
        arr.add (juce::var (obj));
    }
    return juce::var (arr);
}

juce::var BluePrinterWebViewEditor::makeSongsSnapshot() const
{
    juce::Array<juce::var> arr;
    const auto songs = audioProcessor.getSongs();
    arr.ensureStorageAllocated (static_cast<int> (songs.size()));
    for (const auto& song : songs)
        arr.add (songToVar (song));
    return juce::var (arr);
}

juce::var BluePrinterWebViewEditor::makeTransportSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("standalone", juce::JUCEApplicationBase::isStandaloneApp());
    obj->setProperty ("maximised", maximised);
    obj->setProperty ("recording", audioProcessor.isRecordingRequested());
    obj->setProperty ("recordingLength", audioProcessor.getRecordingLengthSamples());
    obj->setProperty ("recordingSampleRate", audioProcessor.getSampleRate());
    obj->setProperty ("playingSnippetId", audioProcessor.getPlayingSnippetId());
    obj->setProperty ("playingPosition", audioProcessor.getPlaybackPositionSamples());
    obj->setProperty ("inputLevel", juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentInputLevel()));
    obj->setProperty ("inputPeak",  juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentInputPeak()));
    obj->setProperty ("recordLevel", juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentRecordLevel()));
    obj->setProperty ("recordPeak",  juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentRecordPeak()));
    obj->setProperty ("outputLevel", juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentOutputLevel()));
    obj->setProperty ("outputPeak",  juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentOutputPeak()));
    obj->setProperty ("loopPlayLevel", juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentLoopPlayLevel()));
    obj->setProperty ("loopPlayPeak",  juce::jlimit (0.0f, 1.0f, audioProcessor.getCurrentLoopPlayPeak()));
    obj->setProperty ("inputClipped",  audioProcessor.isInputClipped());
    obj->setProperty ("recordClipped", audioProcessor.isRecordClipped());
    obj->setProperty ("outputClipped", audioProcessor.isOutputClipped());
    obj->setProperty ("loopClipped",   audioProcessor.isLoopPlayClipped());
    obj->setProperty ("libraryFolder", audioProcessor.getLibraryFolder());
    obj->setProperty ("lastSaveError", audioProcessor.getLastSaveError());
    obj->setProperty ("metronomeEnabled", audioProcessor.getMetronomeEnabled());
    obj->setProperty ("bpm",              audioProcessor.getBpm());
    obj->setProperty ("countInBeats",     audioProcessor.getCountInBeats());
    obj->setProperty ("timeSignatureNumerator",   audioProcessor.getTimeSignatureNumerator());
    obj->setProperty ("timeSignatureDenominator", audioProcessor.getTimeSignatureDenominator());
    obj->setProperty ("loopLevel",        audioProcessor.getLoopLevel());
    obj->setProperty ("dryLevel",         audioProcessor.getDryLevel());
    obj->setProperty ("overdubLevel",     audioProcessor.getOverdubLevel());
    obj->setProperty ("clipGuardEnabled", audioProcessor.isClipGuardEnabled());
    obj->setProperty ("clipGuardCeiling", audioProcessor.getClipGuardCeilingDb());
    obj->setProperty ("clickPitch",        audioProcessor.getClickPitch());
    obj->setProperty ("clickLevel",        audioProcessor.getClickLevel());
    obj->setProperty ("clickOutputOffset", audioProcessor.getClickOutputChannelOffset());
    obj->setProperty ("outputChannels",    audioProcessor.getTotalNumOutputChannels());
    obj->setProperty ("clickAccentPitch",  audioProcessor.getClickAccentPitch());
    obj->setProperty ("clickDecay",        audioProcessor.getClickDecay());
    obj->setProperty ("clickVolume",       audioProcessor.getClickVolume());
    obj->setProperty ("clickAccentVolume", audioProcessor.getClickAccentVolume());
    obj->setProperty ("clickNoise",        audioProcessor.getClickNoise());
    obj->setProperty ("clickSubdivision",  audioProcessor.getClickSubdivision());
    {
        const auto mask = audioProcessor.getClickAccentMask();
        const int beats = juce::jmax (1, audioProcessor.getTimeSignatureNumerator());
        juce::Array<juce::var> accents;
        for (int i = 0; i < beats; ++i)
            accents.add (juce::var (((mask >> i) & 1) != 0));
        obj->setProperty ("clickAccents", juce::var (accents));
    }
    obj->setProperty ("midiClockEnabled", audioProcessor.isMidiClockEnabled());
    obj->setProperty ("midiClockOnRecord", audioProcessor.isMidiClockOnRecord());
    obj->setProperty ("clickDuringCapture", audioProcessor.getClickDuringCapture());
    obj->setProperty ("midiOutputDevice", audioProcessor.getMidiOutputDeviceName());
    {
        auto names = audioProcessor.getAvailableMidiOutputDevices();
        juce::Array<juce::var> arr;
        for (auto& n : names)
            arr.add (juce::var (n));
        obj->setProperty ("midiOutputDeviceList", juce::var (arr));
    }
    obj->setProperty ("preRollActive",    audioProcessor.isPreRollActive());
    obj->setProperty ("transportPosition", static_cast<double> (audioProcessor.getTransportPosition()));
    // Song rehearsal (0066): the click-only transport and its beat position.
    obj->setProperty ("practiceRunning",  audioProcessor.isPracticeRunning());
    obj->setProperty ("practicePosition", static_cast<double> (audioProcessor.getMetronomePosition()));
    // Song v2 (0068): whole-song playback + in-tab section capture state.
    obj->setProperty ("songPlaying", audioProcessor.isSongPlaying());
    obj->setProperty ("songPosition", static_cast<double> (audioProcessor.getSongPosition()));
    obj->setProperty ("songSectionIndex", audioProcessor.getSongSectionIndex());
    obj->setProperty ("songLoopSection", audioProcessor.isSongLoopSection());
    {
        auto* capture = new juce::DynamicObject();
        capture->setProperty ("active", audioProcessor.isSongCapturing());
        capture->setProperty ("preRoll", audioProcessor.isSongCapturePreRoll());
        capture->setProperty ("phase", audioProcessor.isSongCapturePreRoll() ? "countin"
                                             : audioProcessor.isSongCapturing() ? "recording" : "idle");
        capture->setProperty ("bar", audioProcessor.getSongCaptureBar());
        capture->setProperty ("countInBeat", audioProcessor.getSongCaptureCountInBeat());
        capture->setProperty ("songId", audioProcessor.getSongCaptureSongId());
        capture->setProperty ("sectionId", audioProcessor.getSongCaptureSectionId());
        obj->setProperty ("songCapture", juce::var (capture));
    }
    obj->setProperty ("takePending",  audioProcessor.isTakePending());
    obj->setProperty ("takeLength",   static_cast<double> (audioProcessor.getTakeLength()));
    obj->setProperty ("takePlaying",  audioProcessor.isTakePlaying());
    obj->setProperty ("takePosition", static_cast<double> (audioProcessor.getTakePlaybackPos()));
    obj->setProperty ("takeTrimStart", static_cast<double> (audioProcessor.getTakeTrimStart()));
    obj->setProperty ("takeTrimEnd", static_cast<double> (audioProcessor.getTakeTrimEnd()));
    obj->setProperty ("takeUndoAvailable", audioProcessor.isTakeUndoAvailable());
    {
        const auto& peaks = audioProcessor.getTakePeaks();
        juce::Array<juce::var> peakArray;
        peakArray.ensureStorageAllocated (static_cast<int> (peaks.size()));
        for (float p : peaks)
            peakArray.add (juce::var (p));
        obj->setProperty ("takePeaks", juce::var (peakArray));
    }
    obj->setProperty ("takeOverdub", audioProcessor.isTakeOverdub());
    obj->setProperty ("selectedTakeId", audioProcessor.getSelectedTakeId());
    {
        juce::Array<juce::var> takes;
        for (const auto& t : audioProcessor.getTakeList())
        {
            auto* takeObj = new juce::DynamicObject();
            takeObj->setProperty ("id", t.id);
            takeObj->setProperty ("length", static_cast<double> (t.length));
            takes.add (juce::var (takeObj));
        }
        obj->setProperty ("takes", juce::var (takes));
    }
    // Melody extraction (0054): the selected take's cached analysis, if any.
    obj->setProperty ("melodyAnalysing", audioProcessor.isMelodyAnalysing());
    obj->setProperty ("melodyAnalysingTakeId", audioProcessor.getMelodyAnalysingTakeId());
    obj->setProperty ("melodyPlaying", audioProcessor.isMelodyPlaying());
    obj->setProperty ("melodyPlayingSource", audioProcessor.getMelodyPlayingSource());
    obj->setProperty ("melodyPlayingId", audioProcessor.getMelodyPlayingId());
    obj->setProperty ("melodyPosition", static_cast<double> (audioProcessor.getMelodyPlaybackPos()));
    obj->setProperty ("melodyLength", static_cast<double> (audioProcessor.getMelodyLength()));
    // Whether an analysis has completed for the selected take (even if it
    // found no notes) — distinguishes "found nothing" from "not analysed".
    obj->setProperty ("melodyAnalysed",
                      audioProcessor.getTakeMelody (audioProcessor.getSelectedTakeId()) != nullptr);
    {
        juce::Array<juce::var> melodyArray;
        if (const auto* melody = audioProcessor.getTakeMelody (audioProcessor.getSelectedTakeId()))
        {
            obj->setProperty ("melodyKey", melody->key);
            obj->setProperty ("melodyKeyConfidence", melody->keyConfidence);
            melodyArray.ensureStorageAllocated (static_cast<int> (melody->notes.size()));
            for (const auto& note : melody->notes)
            {
                auto* noteObj = new juce::DynamicObject();
                noteObj->setProperty ("startSample", static_cast<double> (note.startSample));
                noteObj->setProperty ("lengthSamples", static_cast<double> (note.lengthSamples));
                noteObj->setProperty ("midi", note.midi);
                noteObj->setProperty ("cents", note.cents);
                melodyArray.add (juce::var (noteObj));
            }
        }
        else
        {
            obj->setProperty ("melodyKey", juce::String());
            obj->setProperty ("melodyKeyConfidence", 0.0);
        }
        obj->setProperty ("melodyNotes", juce::var (melodyArray));
    }
    obj->setProperty ("looperRecording", audioProcessor.isLooperRecording());
    obj->setProperty ("looperPreRoll", audioProcessor.isLooperPreRolling());
    obj->setProperty ("looperPlaying", audioProcessor.isLooperPlaying());
    obj->setProperty ("looperLooping", audioProcessor.isLooperLooping());
    obj->setProperty ("looperOverdub", audioProcessor.isLooperOverdub());
    obj->setProperty ("loopPlaybackReverse", audioProcessor.isLoopPlaybackReverse());
    obj->setProperty ("loopPlaybackHalfSpeed", audioProcessor.isLoopPlaybackHalfSpeed());
    obj->setProperty ("captureStemsEnabled", audioProcessor.isCaptureStemsEnabled());
    obj->setProperty ("stemsAvailable", audioProcessor.hasCaptureStems());
    obj->setProperty ("stemSource", audioProcessor.getStemSource());
    obj->setProperty ("saveDryEnabled", audioProcessor.isSaveDryEnabled());
    obj->setProperty ("takeHasDry", audioProcessor.isTakeHasDry());
    obj->setProperty ("takeReviewDry", audioProcessor.isTakeReviewDry());
    obj->setProperty ("loopHasDry", audioProcessor.isLoopHasDry());
    obj->setProperty ("playingSnippetDry", audioProcessor.isPlayingSnippetDry());
    obj->setProperty ("tunerOpen", audioProcessor.isTunerOpen());
    obj->setProperty ("tunerMonitorMute", audioProcessor.isTunerMonitorMuted());
    obj->setProperty ("tunerFrequency", audioProcessor.getTunerFrequency());
    obj->setProperty ("tunerConfidence", audioProcessor.getTunerConfidence());
    obj->setProperty ("tunerReferencePitch", audioProcessor.getTunerReferencePitch());
    {
        // Note + cents are derived from the frequency and the current
        // reference pitch (Tuner::describePitch), so the UI doesn't have to
        // duplicate the formula.
        juce::String tunerNote;
        float tunerCents = 0.0f;
        Tuner::describePitch (audioProcessor.getTunerFrequency(),
                              audioProcessor.getTunerReferencePitch(),
                              tunerNote, tunerCents);
        obj->setProperty ("tunerNote", tunerNote);
        obj->setProperty ("tunerCents", tunerCents);
    }
    obj->setProperty ("looperCountInBeats", audioProcessor.getLooperCountInBeats());
    obj->setProperty ("looperLengthBars", audioProcessor.getLooperLengthBars());
    obj->setProperty ("looperSourceName", audioProcessor.getLooperSourceName());
    obj->setProperty ("loopUndoAvailable", audioProcessor.isLoopUndoAvailable());
    obj->setProperty ("loopRedoAvailable", audioProcessor.isLoopRedoAvailable());
    obj->setProperty ("looperCropStartBeats", audioProcessor.getLooperCropStartBeats());
    obj->setProperty ("looperCropEndBeats", audioProcessor.getLooperCropEndBeats());
    obj->setProperty ("maxRecordSamples", audioProcessor.getMaxRecordSamples());
    obj->setProperty ("audioLoopStart", static_cast<double> (audioProcessor.getAudioLoopStart()));
    obj->setProperty ("audioLoopLength", static_cast<double> (audioProcessor.getAudioLoopLength()));
    obj->setProperty ("audioLoopPosition", static_cast<double> (audioProcessor.getAudioLoopPosition()));
    {
        // Per-chain output meters (post-volume, muted chains read 0).
        // Pushed at 30 Hz alongside the rest of the transport state.
        juce::Array<juce::var> chainLevels;
        const double chainSampleRate = audioProcessor.getSampleRate();
        for (auto& chain : audioProcessor.getChains())
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("chain", chain->getChainId());
            o->setProperty ("level", juce::jlimit (0.0f, 1.0f, chain->getOutputLevel()));
            o->setProperty ("peak",  juce::jlimit (0.0f, 1.0f, chain->getOutputPeak()));

            // Per-chain cost readout (0047): the smoothed CPU fraction and
            // the sum of active slots' reported latency. Re-read each
            // snapshot so a plugin that changes its latency is picked up.
            const int latencySamples = chain->getActiveLatencySamples();
            o->setProperty ("cpu", juce::jmax (0.0f, chain->getCpuFraction()));
            o->setProperty ("latencySamples", latencySamples);
            o->setProperty ("latencyMs", chainSampleRate > 0.0
                ? static_cast<double> (latencySamples) * 1000.0 / chainSampleRate
                : 0.0);
            chainLevels.add (juce::var (o));
        }
        obj->setProperty ("chainLevels", chainLevels);
    }
    {
        const auto& peaks = audioProcessor.getLooperPeaks();
        juce::Array<juce::var> peakArray;
        peakArray.ensureStorageAllocated (static_cast<int> (peaks.size()));
        for (float p : peaks)
            peakArray.add (juce::var (p));
        obj->setProperty ("audioLoopPeaks", juce::var (peakArray));
    }
    return juce::var (obj);
}

void BluePrinterWebViewEditor::handleSaveSnippet(const juce::var& data)
{
    if (auto* obj = data.getDynamicObject())
    {
        const int id = static_cast<int> (obj->getProperty("id"));
        juce::String startingFolder = obj->getProperty("folder").toString();
        juce::File folder (startingFolder);
        if (! folder.isDirectory())
            folder = juce::File (audioProcessor.getLibraryFolder());

        if (folder.isDirectory())
            saveSnippetWithDialog (id, folder);
        else
            pickLibraryFolderThenSave (id);
    }
}

void BluePrinterWebViewEditor::handleExportSong(const juce::String& songId)
{
    auto start = juce::File::getSpecialLocation (juce::File::userMusicDirectory);
    const auto songs = audioProcessor.getSongs();
    juce::String name = "Song mix";
    for (const auto& song : songs)
        if (song.id == songId)
            name = song.name;
    name = name.retainCharacters ("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_");
    if (name.trim().isEmpty())
        name = "Song mix";

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export song mixdown", start.getChildFile (name + ".wav"), "*.wav");

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (juce::FileBrowserComponent::saveMode
                                        | juce::FileBrowserComponent::canSelectFiles
                                        | juce::FileBrowserComponent::warnAboutOverwriting,
        [safeThis, songId] (const juce::FileChooser& chooser)
        {
            if (safeThis == nullptr)
                return;
            auto file = chooser.getResult();
            safeThis->activeFileChooser.reset();
            if (file == juce::File())
                return;
            if (! file.hasFileExtension ("wav"))
                file = file.withFileExtension (".wav");

            juce::String error;
            if (! safeThis->audioProcessor.exportSongMixdown (songId, file, error))
                safeThis->sendNotification (error, "error");
            else
                safeThis->sendNotification ("Song mixdown exported.", "info");
        });
}
void BluePrinterWebViewEditor::handleSaveLoop()
{
    // One-click save to the library folder, mirroring the take recorder:
    // the loop becomes a snippet and is written to the folder when one is
    // set (lastSaveError is surfaced in the library row on failure).
    const int id = audioProcessor.saveLoopSnippet();
    if (id < 0)
        sendNotification ("There is no captured loop to save.", "error");
}

void BluePrinterWebViewEditor::handleExportSnippet(const juce::var& data)
{
    if (auto* obj = data.getDynamicObject())
    {
        const int id = static_cast<int> (obj->getProperty("id"));
        juce::File start (audioProcessor.getLibraryFolder());
        if (! start.isDirectory())
            start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
        exportSnippetWithDialog (id, start);
    }
}

void BluePrinterWebViewEditor::handleExportSnippetDry(const juce::var& data)
{
    auto* obj = data.getDynamicObject();
    if (obj == nullptr)
        return;

    const int id = static_cast<int> (obj->getProperty ("id"));
    auto snippet = audioProcessor.getLibrary().findById (id);
    if (snippet == nullptr || ! snippet->hasDry())
    {
        sendNotification ("No dry (DI) file is available for this snippet.", "info");
        return;
    }

    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    auto baseName = snippet->name.replaceCharacters ("<>:\"/\\|?*", "_").trim();
    if (baseName.isEmpty())
        baseName = "Snippet-" + juce::String (id);
    auto initialFile = start.getChildFile (baseName + "-DI.wav");

    const auto exts = audioProcessor.getSupportedExportExtensions();
    juce::StringArray patterns;
    for (const auto& ext : exts)
        patterns.add ("*" + ext);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export dry (DI) audio", initialFile, patterns.joinIntoString (";"), true);
    const auto flags = juce::FileBrowserComponent::saveMode
                     | juce::FileBrowserComponent::canSelectFiles
                     | juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, id](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto target = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (target == juce::File())
            return;
        if (target.getFileExtension().isEmpty())
            target = target.withFileExtension (".wav");

        juce::String error;
        if (safeThis->audioProcessor.exportSnippetDryToFile (id, target, error))
            safeThis->sendNotification ("Exported DI to " + target.getFileName(), "ok");
        else
            safeThis->sendNotification ("DI export failed: " + error, "error");
    });
}

void BluePrinterWebViewEditor::handleExportSongTakeDry(const juce::var& data)
{
    auto* obj = data.getDynamicObject();
    if (obj == nullptr)
        return;

    const auto songId = obj->getProperty ("songId").toString();
    const auto sectionId = obj->getProperty ("sectionId").toString();
    const auto takeId = obj->getProperty ("takeId").toString();

    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
    auto initialFile = start.getChildFile (sectionId + "-" + takeId + "-DI.wav");

    const auto exts = audioProcessor.getSupportedExportExtensions();
    juce::StringArray patterns;
    for (const auto& ext : exts)
        patterns.add ("*" + ext);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export song take dry (DI)", initialFile, patterns.joinIntoString (";"), true);
    const auto flags = juce::FileBrowserComponent::saveMode
                     | juce::FileBrowserComponent::canSelectFiles
                     | juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, songId, sectionId, takeId](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto target = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (target == juce::File())
            return;
        if (target.getFileExtension().isEmpty())
            target = target.withFileExtension (".wav");

        juce::String error;
        if (safeThis->audioProcessor.exportSongTakeDryToFile (songId, sectionId, takeId, target, error))
            safeThis->sendNotification ("Exported DI to " + target.getFileName(), "ok");
        else
            safeThis->sendNotification ("DI export failed: " + error, "error");
    });
}

void BluePrinterWebViewEditor::handleImportAudio()
{
    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Import audio files",
        start,
        "*.wav;*.aiff;*.aif;*.flac;*.ogg;*.mp3",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectFiles
               | juce::FileBrowserComponent::canSelectMultipleItems;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        const auto results = chooser.getResults();
        safeThis->activeFileChooser.reset();

        if (results.isEmpty())
            return;

        int imported = 0, skipped = 0;
        juce::String firstError;

        for (const auto& file : results)
        {
            juce::String error;
            if (safeThis->audioProcessor.importAudioFile (file, error) >= 0)
            {
                ++imported;
            }
            else
            {
                ++skipped;
                if (firstError.isEmpty())
                    firstError = error;
            }
        }

        if (imported > 0 && skipped == 0)
            safeThis->sendNotification ("Imported " + juce::String (imported)
                                  + (imported == 1 ? " file." : " files."), "ok");
        else if (imported > 0)
            safeThis->sendNotification ("Imported " + juce::String (imported) + ", skipped "
                                  + juce::String (skipped) + ". " + firstError, "info");
        else
            safeThis->sendNotification ("Import failed: "
                                  + (firstError.isNotEmpty() ? firstError
                                                             : juce::String ("no files selected.")), "error");
    });
}

void BluePrinterWebViewEditor::handleImportAudioData(const juce::var& data)
{
    if (auto* obj = data.getDynamicObject())
    {
        const auto name = obj->getProperty ("name").toString();
        const auto base64 = obj->getProperty ("data").toString();
        if (name.isEmpty() || base64.isEmpty())
            return;

        juce::String error;
        if (audioProcessor.importAudioFromBase64 (name, base64, error) >= 0)
            sendNotification ("Imported " + name + ".", "ok");
        else
            sendNotification ("Import failed: " + error, "error");
    }
}

void BluePrinterWebViewEditor::handleRevealSnippet(const juce::var& data)
{
    if (auto* obj = data.getDynamicObject())
    {
        const int id = static_cast<int> (obj->getProperty("id"));
        auto snippet = audioProcessor.getLibrary().findById (id);
        if (snippet == nullptr)
            return;
        juce::File target;
        if (snippet->savedPath.isNotEmpty())
            target = juce::File (snippet->savedPath);
        else
            target = juce::File (audioProcessor.getLibraryFolder());
        if (target.exists())
            target.revealToUser();
    }
}

void BluePrinterWebViewEditor::handleChooseLibraryFolder()
{
    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);
    pickLibraryFolder (start);
}

void BluePrinterWebViewEditor::handleOpenLibraryFolder()
{
    auto folder = juce::File (audioProcessor.getLibraryFolder());
    if (folder.isDirectory())
        folder.startAsProcess();
}

void BluePrinterWebViewEditor::handleCopyDiagnostics()
{
    juce::SystemClipboard::copyTextToClipboard (audioProcessor.buildDiagnosticsReport());
    sendNotification ("Diagnostics copied to the clipboard.", "ok");
}

void BluePrinterWebViewEditor::handleOpenDiagnosticsFolder()
{
    auto folder = audioProcessor.getDiagnosticsFolder();
    folder.createDirectory();
    folder.revealToUser();
}

void BluePrinterWebViewEditor::saveSnippetWithDialog(int snippetId, const juce::File& startingFolder)
{
    auto snippet = audioProcessor.getLibrary().findById (snippetId);
    if (snippet == nullptr)
    {
        sendNotification ("Snippet no longer exists.", "error");
        return;
    }

    auto defaultName = snippet->name.isNotEmpty() ? snippet->name : ("Snippet-" + juce::String (snippet->id));
    auto sanitized = defaultName.replaceCharacters ("<>:\"/\\|?*", "_");
    auto startingFile = startingFolder.getChildFile (sanitized + ".wav");

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Save snippet as WAV",
        startingFile,
        "*.wav",
        true);

    auto flags = juce::FileBrowserComponent::saveMode
               | juce::FileBrowserComponent::canSelectFiles
               | juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, snippetId](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();

        if (result == juce::File())
        {
            safeThis->sendNotification ("Save cancelled.", "info");
            return;
        }

        auto target = result;
        if (target.isDirectory())
            target = target.getChildFile ("snippet.wav");

        if (! target.hasFileExtension (".wav"))
            target = target.withFileExtension (".wav");

        auto folder = target.getParentDirectory();
        auto snippet = safeThis->audioProcessor.getLibrary().findById (snippetId);
        if (snippet == nullptr)
        {
            safeThis->sendNotification ("Snippet no longer exists.", "error");
            return;
        }

        juce::String outPath, outError;
        if (safeThis->audioProcessor.getLibrary().saveSnippetToFolder (*snippet, folder, outPath, outError))
        {
            safeThis->audioProcessor.getLibrary().markSaved (snippetId, outPath);
            safeThis->audioProcessor.setLibraryFolder (folder);
            safeThis->sendNotification ("Saved snippet to " + outPath, "ok");
        }
        else
        {
            safeThis->sendNotification ("Save failed: " + outError, "error");
        }
    });
}

void BluePrinterWebViewEditor::exportSnippetWithDialog(int snippetId, const juce::File& startingFolder)
{
    auto snippet = audioProcessor.getLibrary().findById (snippetId);
    if (snippet == nullptr)
    {
        sendNotification ("Snippet no longer exists.", "error");
        return;
    }

    auto defaultName = snippet->name.isNotEmpty() ? snippet->name : ("Snippet-" + juce::String (snippet->id));
    auto sanitized = defaultName.replaceCharacters ("<>:\"/\\|?*", "_");
    auto startingFile = startingFolder.getChildFile (sanitized + ".wav");

    // Offer every format this build can actually write.
    juce::String wildcard;
    for (const auto& extension : audioProcessor.getSupportedExportExtensions())
    {
        if (wildcard.isNotEmpty())
            wildcard << ";";
        wildcard << "*" << extension;
    }
    if (wildcard.isEmpty())
        wildcard = "*.wav";

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export snippet as",
        startingFile,
        wildcard,
        true);

    auto flags = juce::FileBrowserComponent::saveMode
               | juce::FileBrowserComponent::canSelectFiles
               | juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, snippetId](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();

        if (result == juce::File())
        {
            safeThis->sendNotification ("Export cancelled.", "info");
            return;
        }

        auto target = result;
        if (target.isDirectory())
            target = target.getChildFile ("snippet.wav");
        if (target.getFileExtension().isEmpty())
            target = target.withFileExtension (".wav");

        // Export is a finished file, so the non-destructive snippet gain is
        // baked in here (unlike the library save, which stays at unity).
        juce::String error;
        if (safeThis->audioProcessor.exportSnippetToFile (snippetId, target, true, error))
            safeThis->sendNotification ("Exported to " + target.getFullPathName(), "ok");
        else
            safeThis->sendNotification ("Export failed: " + error, "error");
    });
}

void BluePrinterWebViewEditor::handleExportStems(const juce::var& data)
{
    juce::String source = "take";
    if (auto* obj = data.getDynamicObject())
        source = obj->getProperty ("source").toString();

    if (! audioProcessor.hasCaptureStems() || audioProcessor.getStemSource() != source)
    {
        sendNotification ("No stems captured for this take. Turn on Capture stems "
                          "before recording to capture stems.", "error");
        return;
    }

    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    const auto defaultName = source == "loop" ? juce::String ("Loop stems")
                                             : juce::String ("Take stems");
    exportStemsWithDialog (source, start.getChildFile (defaultName + ".wav"));
}

void BluePrinterWebViewEditor::exportStemsWithDialog(const juce::String& source,
                                                     const juce::File& startingFile)
{
    juce::String wildcard;
    for (const auto& extension : audioProcessor.getSupportedExportExtensions())
    {
        if (wildcard.isNotEmpty())
            wildcard << ";";
        wildcard << "*" << extension;
    }
    if (wildcard.isEmpty())
        wildcard = "*.wav";

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export stems as", startingFile, wildcard, true);

    auto flags = juce::FileBrowserComponent::saveMode
               | juce::FileBrowserComponent::canSelectFiles
               | juce::FileBrowserComponent::warnAboutOverwriting;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, source](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();

        if (result == juce::File())
        {
            safeThis->sendNotification ("Export cancelled.", "info");
            return;
        }

        auto target = result;
        if (target.isDirectory())
            target = target.getChildFile ("stems.wav");
        if (target.getFileExtension().isEmpty())
            target = target.withFileExtension (".wav");

        juce::String error;
        if (safeThis->audioProcessor.exportStems (source, target, error))
        {
            auto message = "Exported stems to " + target.getParentDirectory().getFullPathName();
            if (error.isNotEmpty())
                message << " (some failed: " << error << ")";
            safeThis->sendNotification (message, error.isEmpty() ? "ok" : "error");
        }
        else
        {
            safeThis->sendNotification ("Stem export failed: " + error, "error");
        }
    });
}

void BluePrinterWebViewEditor::pickLibraryFolder(const juce::File& startingFolder)
{
    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Choose library folder",
        startingFolder,
        "",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectDirectories;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (result == juce::File())
        {
            safeThis->sendNotification ("Folder selection cancelled.", "info");
            return;
        }
        safeThis->audioProcessor.setLibraryFolder (result);
        safeThis->sendNotification ("Library folder set to " + result.getFullPathName(), "ok");
    });
}

void BluePrinterWebViewEditor::pickLibraryFolderThenSave(int pendingSnippetId)
{
    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Choose library folder, then save snippet",
        start,
        "",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectDirectories;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, pendingSnippetId](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto folder = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (folder == juce::File())
        {
            safeThis->sendNotification ("Folder selection cancelled.", "info");
            return;
        }
        safeThis->audioProcessor.setLibraryFolder (folder);
        safeThis->saveSnippetWithDialog (pendingSnippetId, folder);
    });
}

void BluePrinterWebViewEditor::sendNotification(const juce::String& message, const juce::String& level)
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("message", message);
    obj->setProperty ("level", level);
    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendNotifyEvent), juce::var (obj));
}

juce::String BluePrinterWebViewEditor::defaultChainId() const
{
    const auto& all = audioProcessor.getChains();
    return all.empty() ? juce::String() : all.front()->getChainId();
}

void BluePrinterWebViewEditor::openVst3Editor (const juce::String& chain, int slotIndex)
{
    auto* target = audioProcessor.getChainById (chain);
    if (target == nullptr)
        return;
    auto& windowMap = editorWindows[chain];

    // If there's already an editor open for this slot, just bring it forward.
    if (windowMap.count (slotIndex) > 0)
    {
        if (auto* existing = windowMap[slotIndex].get())
            existing->toFront (true);
        return;
    }

    auto* plugin = target->getPlugin (slotIndex);
    if (plugin == nullptr)
        return;

    std::unique_ptr<juce::AudioProcessorEditor> editor (plugin->createEditorIfNeeded());
    if (editor == nullptr)
    {
        sendNotification ("This plugin has no editor UI.", "info");
        return;
    }

    const auto chainName = target->getName();
    const auto label = chainName.isNotEmpty() ? chainName : "chain";
    auto title = plugin->getName() + " (" + label + " " + juce::String (slotIndex + 1) + ")";
    auto window = std::make_unique<Vst3EditorWindow> (title,
                                                      juce::Colours::darkgrey,
                                                      true,  // has close button
                                                      true); // has title bar
    window->pluginPtr = plugin;
    // The native X button must clean up the right editor-window map
    // entry. Without this the window just hides, the map keeps a
    // stale unique_ptr, and the next "Edit" click is a no-op. The
    // window's *current* key is resolved at close time rather than
    // captured here: a slot move re-keys the map (rekeyVst3EditorWindows),
    // so a captured slotIndex could point at the wrong slot.
    auto* windowPtr = static_cast<juce::DialogWindow*> (window.get());
    window->onCloseRequested = [this, chain, windowPtr]()
    {
        const auto chainIt = editorWindows.find (chain);
        if (chainIt == editorWindows.end())
            return;
        auto& windowMap = chainIt->second;
        for (auto it = windowMap.begin(); it != windowMap.end(); ++it)
        {
            if (it->second.get() == windowPtr)
            {
                closeVst3Editor (chain, it->first, true);
                return;
            }
        }
    };
    window->setContentOwned (editor.release(), true);
    window->centreWithSize (window->getContentComponent()->getWidth(),
                            window->getContentComponent()->getHeight());
    window->setVisible (true);

    windowMap[slotIndex] = std::move (window);
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::closeVst3Editor (const juce::String& chain, int slotIndex, bool deleteAfterClose)
{
    juce::ignoreUnused (deleteAfterClose);
    const auto chainIt = editorWindows.find (chain);
    if (chainIt == editorWindows.end())
        return;
    auto& windowMap = chainIt->second;
    const auto it = windowMap.find (slotIndex);
    if (it == windowMap.end())
        return;
    // Clear the close callback before destroying the window so a
    // re-entrant closeButtonPressed() (e.g. from the native X being
    // clicked as we're tearing down) doesn't try to call back into us
    // mid-destruction. The map's pointer type is juce::DialogWindow;
    // the actual object is a Vst3EditorWindow.
    if (auto* w = static_cast<Vst3EditorWindow*> (it->second.get()))
        w->onCloseRequested = nullptr;
    // Dropping the unique_ptr deletes the DialogWindow, which deletes the
    // AudioProcessorEditor (set via setContentOwned).
    windowMap.erase (it);
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::closeAllVst3Editors()
{
    editorWindows.clear();
}

void BluePrinterWebViewEditor::rekeyVst3EditorWindows()
{
    // Re-key every chain's editor map so a slot that was moved stays
    // attached to its window. The plugin instance survives the move
    // (the move just shifts the slot index), so we match each window's
    // stored plugin pointer against the chain's current slots instead of
    // looking up the old key's path — by now that path belongs to a
    // different slot, so it would resolve to the wrong index.
    for (auto& chainEntry : editorWindows)
    {
        auto* chain = audioProcessor.getChainById (chainEntry.first);
        auto& windowMap = chainEntry.second;
        if (chain == nullptr)
        {
            // Chain gone: drop any lingering windows.
            windowMap.clear();
            continue;
        }
        if (windowMap.empty())
            continue;

        std::map<int, std::unique_ptr<juce::DialogWindow>> rebuilt;
        for (auto& entry : windowMap)
        {
            auto* window = static_cast<Vst3EditorWindow*> (entry.second.get());
            auto* plugin = window != nullptr ? window->pluginPtr : nullptr;
            int newIndex = -1;
            if (plugin != nullptr)
            {
                for (int i = 0; i < chain->getNumPlugins(); ++i)
                {
                    if (chain->getPlugin (i) == plugin)
                    {
                        newIndex = i;
                        break;
                    }
                }
            }
            if (newIndex >= 0)
                rebuilt[newIndex] = std::move (entry.second);
            // If the plugin is gone (slot removed / instance replaced) the
            // unique_ptr drops here, closing the window.
        }
        windowMap = std::move (rebuilt);
    }
}

void BluePrinterWebViewEditor::emitVst3ChainSnapshot()
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("folder", Vst3Library::getDefaultVst3Folder().getFullPathName());

    // How many input channels the current bus layout provides — the UI
    // renders that many per-chain input checkboxes.
    obj->setProperty ("inputChannels", audioProcessor.getTotalNumInputChannels());
    obj->setProperty ("outputChannels", audioProcessor.getTotalNumOutputChannels());

    // Every chain. The shape of each chain's state is what
    // PluginChain::getChainState emits — { id, name, inputs, wantsMidi,
    // recordOnCapture, volume, muted, midiChannels, slots: [{ path,
    // bypassed, name }] } — so the frontend can render an arbitrary
    // number of panels.
    juce::Array<juce::var> chainsArray;
    for (auto& chain : audioProcessor.getChains())
        chainsArray.add (chain->getChainState());
    obj->setProperty ("chains", chainsArray);

    // The cached scan result is owned by the shared Vst3Library so it
    // survives host save/load. Reading it here means the "Available
    // plugins" list is restored on launch without re-walking the
    // VST3 folder.
    {
        const auto available = audioProcessor.getVst3Library().getAvailablePlugins();
        if (auto* arr = available.getArray())
            obj->setProperty ("plugins", juce::var (*arr));
        else
            obj->setProperty ("plugins", juce::var (juce::Array<juce::var>()));
    }

    // Hand the blocklist to the UI so it can show the user which
    // plugins are being skipped and let them unblock entries. The
    // blocklist is folder-wide (shared between both chains).
    {
        juce::Array<juce::var> blocklist;
        for (const auto& path : audioProcessor.getVst3Library().getBlocklist())
            blocklist.add (path);
        obj->setProperty ("blocklist", blocklist);
    }

    // Tell the UI which FX slots currently have an open native
    // editor window, so it can show "Close" instead of "Edit" for
    // those rows and let the user close the window from the chain
    // panel. Each entry includes the chain id so the UI knows which
    // panel's "Close" button to wire up.
    {
        juce::Array<juce::var> openEditors;
        auto pushOpen = [&openEditors](const juce::String& chain,
                                       const std::map<int, std::unique_ptr<juce::DialogWindow>>& windowMap)
        {
            for (const auto& entry : windowMap)
            {
                auto* o = new juce::DynamicObject();
                o->setProperty ("chain", chain);
                o->setProperty ("index", entry.first);
                openEditors.add (juce::var (o));
            }
        };
        for (const auto& chainEntry : editorWindows)
            pushOpen (chainEntry.first, chainEntry.second);
        obj->setProperty ("openEditors", openEditors);
    }

    obj->setProperty ("restoreError", audioProcessor.getLastChainRestoreError());
    obj->setProperty ("restoring", audioProcessor.isChainRestoreInProgress());
    obj->setProperty ("chainPresets", audioProcessor.getChainPresetsSnapshot());
    obj->setProperty ("quarantine", audioProcessor.getPluginQuarantineSnapshot());

    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (obj));
}

void BluePrinterWebViewEditor::refreshChainEditorBindings()
{
    // Wire each chain's slot-removal callback so a removed slot closes
    // its editor window, and drop window maps for chains that no
    // longer exist. Also un-wire stale chains' callbacks (they'd fire
    // after removeChain's clear() otherwise).
    juce::StringArray liveIds;
    for (auto& chain : audioProcessor.getChains())
    {
        const juce::String chainId = chain->getChainId();
        liveIds.add (chainId);
        chain->onSlotRemoved = [this, chainId](int index)
        {
            const auto chainIt = editorWindows.find (chainId);
            if (chainIt != editorWindows.end())
                chainIt->second.erase (index);
        };
    }
    for (auto it = editorWindows.begin(); it != editorWindows.end();)
    {
        if (! liveIds.contains (it->first))
            it = editorWindows.erase (it);
        else
            ++it;
    }
}

void BluePrinterWebViewEditor::handleAddChain (const juce::var& data)
{
    const auto name = getStringProp (data, "name", {});
    int mask = ChainInputBoth;
    if (auto* arr = data["inputs"].getArray())
    {
        mask = ChainInputNone;
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 0 && ch < 8)
                mask |= (1 << ch);
        }
    }
    const bool wantsMidi = ! data.hasProperty ("wantsMidi")
                        || static_cast<bool> (data["wantsMidi"]);
    const bool record = ! data.hasProperty ("recordOnCapture")
                     || static_cast<bool> (data["recordOnCapture"]);

    const auto id = audioProcessor.addChain (name, mask, wantsMidi, record);
    if (id.isEmpty())
    {
        sendNotification ("Failed to add chain.", "error");
        return;
    }
    refreshChainEditorBindings();
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleRemoveChain (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    if (chainId.isEmpty())
        return;
    if (audioProcessor.removeChain (chainId))
    {
        refreshChainEditorBindings();
        emitVst3ChainSnapshot();
    }
}

void BluePrinterWebViewEditor::handleRenameChain (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const auto name = getStringProp (data, "name", {});
    if (chainId.isEmpty() || name.isEmpty())
        return;
    if (audioProcessor.renameChain (chainId, name))
        emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleSetChainInputs (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    uint32_t mask = ChainInputNone;
    if (auto* arr = data["inputs"].getArray())
    {
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 0 && ch < ChainRouting::maxBusChannels)
                mask |= (uint32_t (1) << ch);
        }
    }
    if (chainId.isNotEmpty())
        audioProcessor.setChainInputs (chainId, mask);
}

void BluePrinterWebViewEditor::handleSetChainOutput (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const int outputOffset = static_cast<int> (data["outputOffset"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainOutput (chainId, outputOffset);
}

void BluePrinterWebViewEditor::handleSetChainRecord (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool enabled = static_cast<bool> (data["enabled"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainRecordOnCapture (chainId, enabled);
}

void BluePrinterWebViewEditor::handleSetChainVolume (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    if (chainId.isNotEmpty())
        audioProcessor.setChainVolume (chainId, static_cast<float> (data["volume"]));
}

void BluePrinterWebViewEditor::handleSetChainMute (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool muted = static_cast<bool> (data["muted"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMute (chainId, muted);
}

void BluePrinterWebViewEditor::handleSetChainMonitorSolo (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool solo = static_cast<bool> (data["solo"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMonitorSolo (chainId, solo);
}

void BluePrinterWebViewEditor::handleSetChainMonitorMute (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    const bool muted = static_cast<bool> (data["muted"]);
    if (chainId.isNotEmpty())
        audioProcessor.setChainMonitorMute (chainId, muted);
}

void BluePrinterWebViewEditor::handleSetChainMidiChannels (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", {});
    uint16_t mask = 0;
    if (auto* arr = data["channels"].getArray())
    {
        for (const auto& v : *arr)
        {
            const int ch = static_cast<int> (v);
            if (ch >= 1 && ch <= 16)
                mask = static_cast<uint16_t> (mask | (1u << (ch - 1)));
        }
    }
    if (chainId.isNotEmpty())
        audioProcessor.setChainMidiChannels (chainId, mask);
}

void BluePrinterWebViewEditor::handleSaveChainPreset (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", defaultChainId());
    const auto name = getStringProp (data, "name", {});
    const bool overwrite = static_cast<bool> (data.getProperty ("overwrite", false));

    juce::String error;
    if (! audioProcessor.saveChainPreset (chainId, name, overwrite, error))
    {
        sendNotification (error == "exists"
                              ? "A preset named \"" + name.trim() + "\" already exists."
                              : (error.isNotEmpty() ? error : "Could not save the preset."),
                          "error");
        return;
    }

    sendNotification ("Saved preset \"" + name.trim() + "\".", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleLoadChainPreset (const juce::var& data)
{
    const auto chainId = getStringProp (data, "chain", defaultChainId());
    const auto file = getStringProp (data, "file", {});

    juce::String error, warning;
    if (! audioProcessor.loadChainPreset (chainId, file, error, warning))
    {
        sendNotification (error.isNotEmpty() ? error : "Could not load the preset.", "error");
        return;
    }

    sendNotification (warning.isNotEmpty() ? warning : juce::String ("Loaded preset."),
                      warning.isNotEmpty() ? "info" : "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleRenameChainPreset (const juce::var& data)
{
    const auto file = getStringProp (data, "file", {});
    const auto name = getStringProp (data, "name", {});
    const bool overwrite = static_cast<bool> (data.getProperty ("overwrite", false));

    juce::String error;
    if (! audioProcessor.renameChainPreset (file, name, overwrite, error))
    {
        sendNotification (error == "exists"
                              ? "A preset named \"" + name.trim() + "\" already exists."
                              : (error.isNotEmpty() ? error : "Could not rename the preset."),
                          "error");
        return;
    }

    sendNotification ("Renamed preset to \"" + name.trim() + "\".", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleDeleteChainPreset (const juce::var& data)
{
    const auto file = getStringProp (data, "file", {});

    juce::String error;
    if (! audioProcessor.deleteChainPreset (file, error))
    {
        sendNotification (error.isNotEmpty() ? error : "Could not delete the preset.", "error");
        return;
    }

    sendNotification ("Deleted preset.", "ok");
    emitVst3ChainSnapshot();
}

void BluePrinterWebViewEditor::handleResizeEditor (const juce::var& data)
{
    if (data.getDynamicObject() == nullptr)
        return;

    // dWidth is a device-pixel delta from the corner grip. Apply it to the
    // current width, clamp to the design limits and re-derive the height
    // from the locked aspect ratio, then resize (the standalone wrapper
    // resizes its window to contain the editor; a DAW may ignore it).
    const auto delta = static_cast<int> (std::lround (static_cast<double> (data["dWidth"])));
    if (delta == 0)
        return;

    // A manual grip resize leaves maximise: the new bounds become the size
    // Restore would have returned to, so the next toggle maximises afresh.
    if (maximised)
    {
        maximised = false;
        applyEditorSizeLimits();
    }

    const auto newWidth = juce::jlimit (minDesignWidth, maxDesignWidth, getWidth() + delta);
    const auto newHeight = juce::roundToInt (static_cast<double> (newWidth) / designAspect);

    if (newWidth != getWidth() || newHeight != getHeight())
        setSize (newWidth, newHeight);
}

void BluePrinterWebViewEditor::handleSetMaximised (const juce::var& data)
{
    if (auto* obj = data.getDynamicObject())
        setWindowMaximised (static_cast<bool> (obj->getProperty ("enabled")));
}

void BluePrinterWebViewEditor::setWindowMaximised (bool shouldBeMaximised)
{
    // In a DAW the host owns the top-level window, so there is nothing to
    // maximise. The UI hides the control when `standalone` is false; this
    // guard keeps a stray event inert too.
    if (! juce::JUCEApplicationBase::isStandaloneApp())
        return;

    if (shouldBeMaximised == maximised)
        return;

    auto* window = dynamic_cast<juce::DocumentWindow*> (getTopLevelComponent());
    if (window == nullptr)
        return;

    auto& displays = juce::Desktop::getInstance().getDisplays();

    if (shouldBeMaximised)
    {
        preMaximiseEditorWidth  = getWidth();
        preMaximiseEditorHeight = getHeight();
        preMaximiseWindowPosition = window->getScreenPosition();

        const auto* display = displays.getDisplayForRect (window->getScreenBounds());
        if (display == nullptr)
            display = displays.getPrimaryDisplay();

        if (display == nullptr)
            return;

        const auto workArea = display->userArea;
        const int chromeWidth  = juce::jmax (0, window->getWidth()  - getWidth());
        const int chromeHeight = juce::jmax (0, window->getHeight() - getHeight());

        const auto content = EditorWindowMath::computeFillContentSize (
            workArea.getWidth(), workArea.getHeight(),
            chromeWidth, chromeHeight,
            minDesignWidth, minDesignHeight);

        if (content.width <= 0 || content.height <= 0)
            return;

        // The normal editor constrainer fixes the 960:700 ratio and caps the
        // window at 2x. Relax it first so the standalone wrapper accepts the
        // full work-area rectangle (the UI's Fit mode stretches to the width).
        relaxEditorSizeLimits();

        applyingWindowLayout = true;
        setSize (content.width, content.height);

        // Centre using the computed window size rather than reading the
        // wrapper's bounds back: the standalone wrapper may resize itself
        // on the next message-loop turn.
        window->setTopLeftPosition (workArea.getCentreX() - (content.width + chromeWidth) / 2,
                                    workArea.getCentreY() - (content.height + chromeHeight) / 2);
        applyingWindowLayout = false;

        // Anything armed by the resize must not reach the properties file.
        editorSizePersistPending = false;
        maximised = true;
        if (titleBarMaximiseButton != nullptr)
        {
            titleBarMaximiseButton->setToggleState (true, juce::dontSendNotification);
            titleBarMaximiseButton->setTooltip ("Restore");
        }
    }
    else
    {
        const int restoreWidth = preMaximiseEditorWidth > 0 ? preMaximiseEditorWidth : designWidth;
        const int restoreHeight = preMaximiseEditorHeight > 0
            ? preMaximiseEditorHeight
            : juce::roundToInt (static_cast<double> (restoreWidth) / designAspect);

        applyingWindowLayout = true;
        setSize (restoreWidth, restoreHeight);

        // Clamp the remembered position to the display it lands on, so a
        // monitor change while maximised can't strand the window off-screen.
        auto position = preMaximiseWindowPosition;
        const auto bounds = window->getBounds().withPosition (position);
        const auto* display = displays.getDisplayForRect (bounds);
        if (display == nullptr)
            display = displays.getPrimaryDisplay();

        if (display != nullptr)
        {
            const auto area = display->userArea;
            position.x = juce::jlimit (area.getX(),
                                       juce::jmax (area.getX(), area.getRight() - bounds.getWidth()),
                                       position.x);
            position.y = juce::jlimit (area.getY(),
                                       juce::jmax (area.getY(), area.getBottom() - bounds.getHeight()),
                                       position.y);
        }

        window->setTopLeftPosition (position);

        // Back to the normal aspect-locked resize limits before the next
        // user-driven resize reaches the wrapper.
        applyEditorSizeLimits();
        applyingWindowLayout = false;

        editorSizePersistPending = false;
        maximised = false;
        if (titleBarMaximiseButton != nullptr)
        {
            titleBarMaximiseButton->setToggleState (false, juce::dontSendNotification);
            titleBarMaximiseButton->setTooltip ("Maximise");
        }
    }
}

void BluePrinterWebViewEditor::applyEditorSizeLimits()
{
    if (auto* constrainer = getConstrainer())
    {
        constrainer->setSizeLimits (minDesignWidth, minDesignHeight, maxDesignWidth, maxDesignHeight);
        constrainer->setFixedAspectRatio (designAspect);
    }
}

void BluePrinterWebViewEditor::relaxEditorSizeLimits()
{
    if (auto* constrainer = getConstrainer())
    {
        constrainer->setSizeLimits (minDesignWidth, minDesignHeight, 100000, 100000);
        constrainer->setFixedAspectRatio (0.0);
    }
}

void BluePrinterWebViewEditor::scanVst3Folder (const juce::File& folder)
{
    // Drop the request if a scan is already in flight so we don't race
    // on the active scan state.
    if (activeScan != nullptr)
        return;

    if (! folder.isDirectory())
    {
        sendNotification ("Folder not found: " + folder.getFullPathName(), "error");
        return;
    }

    auto state = std::make_unique<Vst3ScanState>();
    state->folder = folder;
    state->files  = Vst3Library::findVst3Files (folder);
    activeScan = std::move (state);

    // Push an empty chain snapshot so the UI can show the folder path
    // right away. The PluginChain's cached scan result is left alone
    // until the scan finishes; this just refreshes the frontend.
    {
        auto* empty = new juce::DynamicObject();
        empty->setProperty ("folder", folder.getFullPathName());
        empty->setProperty ("plugins", juce::var (juce::Array<juce::var>()));
        webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (empty));
    }

    emitScanProgress (true, 0, activeScan->files.size(), juce::String());
}

void BluePrinterWebViewEditor::scanDefaultVst3Folder()
{
    scanVst3Folder (Vst3Library::getDefaultVst3Folder());
}

void BluePrinterWebViewEditor::runScanStep()
{
    if (activeScan == nullptr)
        return;

    // The per-file describe runs on a worker thread (see
    // Vst3Library::describeVst3FileAsync) so a misbehaving .vst3 —
    // modal license dialog, hung initialize(), throwing factory call —
    // can be timed out and skipped without ever blocking the message
    // thread. While a describe is in flight we just wait for its
    // callback to advance the index.
    if (activeScan->asyncScanInFlight)
        return;

    const int idx = activeScan->currentIndex;
    const int total = activeScan->files.size();

    if (idx >= total)
    {
        // Commit the accumulated plugin list to the Vst3Library (which
        // persists it in the host state) and push the final snapshot.
        // The scan result rides in the same persisted bundle as the
        // chains, so arm the debounced save or the list would vanish
        // on the next launch.
        audioProcessor.getVst3Library().setAvailablePlugins (juce::var (activeScan->pluginArray));
        audioProcessor.persistPluginChain();
        {
            auto* result = new juce::DynamicObject();
            result->setProperty ("folder", activeScan->folder.getFullPathName());
            result->setProperty ("plugins", juce::var (activeScan->pluginArray));
            webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ChainEvent), juce::var (result));
        }

        emitScanProgress (false, total, total, juce::String());
        activeScan.reset();
        return;
    }

    const auto& file = activeScan->files[idx];
    activeScan->asyncScanInFlight = true;

    // Same timeout as addPluginAsync: 10s is enough for any well-behaved
    // VST3 factory call, and short enough that one bad plugin doesn't
    // stall the whole folder scan.
    constexpr int kDescribeTimeoutMs = 10000;

    audioProcessor.getVst3Library().describeVst3FileAsync (
        file, kDescribeTimeoutMs,
        [this, file, weakToken = std::weak_ptr<int> (aliveToken)]
        (const Vst3Library::DescribeResult& result)
        {
            // The editor may have been destroyed (or the scan reset)
            // while the worker was running. Bail out without touching
            // any editor state in that case — the DescribeWaiter is
            // self-deleting so we don't have to clean it up here.
            if (weakToken.expired() || disposed.load (std::memory_order_acquire))
                return;
            if (activeScan == nullptr)
                return;

            if (result.timedOut)
            {
                sendNotification ("Timed out scanning " + file.getFileName()
                                  + ". You can block this plugin so it isn't tried again.",
                                  "error");
            }
            else if (result.error.isNotEmpty())
            {
                sendNotification ("Failed to scan " + file.getFileName() + ": "
                                  + result.error, "error");
            }
            else if (auto* arr = result.descriptions.getArray())
            {
                for (const auto& v : *arr)
                    activeScan->pluginArray.add (v);
            }

            const int nextIndex = activeScan->currentIndex + 1;
            emitScanProgress (true, nextIndex, activeScan->files.size(), file.getFileName());
            activeScan->asyncScanInFlight = false;
            activeScan->currentIndex = nextIndex;
        });
}

void BluePrinterWebViewEditor::emitScanProgress (bool active, int current, int total, const juce::String& currentFile)
{
    auto* p = new juce::DynamicObject();
    p->setProperty ("active", active);
    p->setProperty ("current", current);
    p->setProperty ("total", total);
    p->setProperty ("folder", activeScan != nullptr ? activeScan->folder.getFullPathName() : juce::String());
    p->setProperty ("currentFile", currentFile);
    webView.emitEventIfBrowserIsVisible (juce::Identifier (backendVst3ScanProgressEvent), juce::var (p));
}

void BluePrinterWebViewEditor::addVst3FromPath (const juce::String& chain, const juce::File& vst3File,
                                                const juce::String& pluginId)
{
    // The path may be a loose .vst3 binary OR a .vst3 bundle directory
    // (e.g. ...\Axxess.vst3, whose real binary lives inside
    // Contents/x86_64-win/). exists() covers both; existsAsFile() would
    // reject bundle directories.
    if (! vst3File.exists())
    {
        sendNotification ("Plugin file not found: " + vst3File.getFullPathName(), "error");
        return;
    }

    auto* target = audioProcessor.getChainById (chain);
    if (target == nullptr)
    {
        sendNotification ("Chain no longer exists.", "error");
        return;
    }

    // Same-chain duplicates are rejected up front: two instances of the
    // same .vst3 in one chain crash some plugins (Neural DSP "X" amp
    // sims — heap fault in the first instance's window proc when the
    // second one is prepared). Duplicates across different chains are
    // fine and stay allowed.
    if (target->hasPluginFile (vst3File, pluginId))
    {
        sendNotification (vst3File.getFileName() + " is already in this chain.", "error");
        return;
    }

    // Async load with a 10s timeout. The worker thread runs the
    // VST3 factory call (which can pop up a modal license dialog
    // for expired-license plugins), so the message thread stays
    // responsive and we can bail out if the plugin hangs.
    // A manual add also lifts any quarantine on this plugin: the user
    // is explicitly asking for a fresh try. If it crashes again, the
    // next restore quarantines it anew (the failed add was never
    // persisted).
    audioProcessor.clearPluginQuarantineForFile (vst3File.getFileName());
    // Record the plugin about to load (message thread; the load drivers
    // run there) so even a fail-fast crash mid-load leaves a nameable
    // suspect for the next launch's quarantine.
    audioProcessor.notifyPluginLoadStarting (vst3File.getFileName());
    constexpr int kLoadTimeoutMs = 10000;
    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    target->addPluginAsync (
        vst3File, kLoadTimeoutMs,
        [safeThis, vst3File](int slotIndex,
                             const juce::String& name,
                             const juce::String& error,
                             bool timedOut)
        {
            if (safeThis == nullptr)
                return;
            if (timedOut)
            {
                // The worker thread may still be creating the instance
                // after a timeout, so the load-op stays set: a crash
                // from that abandoned worker must still be nameable.
                auto* payload = new juce::DynamicObject();
                payload->setProperty ("path",   vst3File.getFullPathName());
                payload->setProperty ("name",   vst3File.getFileName());
                payload->setProperty ("error",  error);
                payload->setProperty ("timedOut", true);
                safeThis->webView.emitEventIfBrowserIsVisible (
                    juce::Identifier (backendVst3LoadFailedEvent), juce::var (payload));
                safeThis->sendNotification ("Timed out loading " + vst3File.getFileName()
                                  + ". You can block this plugin so it isn't tried again.", "error");
                return;
            }

            if (slotIndex < 0)
            {
                // Real load failure: the worker returned, nothing is in
                // flight anymore.
                safeThis->audioProcessor.notifyPluginLoadFinished();
                auto* payload = new juce::DynamicObject();
                payload->setProperty ("path",   vst3File.getFullPathName());
                payload->setProperty ("name",   vst3File.getFileName());
                payload->setProperty ("error",  error);
                payload->setProperty ("timedOut", false);
                safeThis->webView.emitEventIfBrowserIsVisible (
                    juce::Identifier (backendVst3LoadFailedEvent), juce::var (payload));
                safeThis->sendNotification ("Failed to add plugin: " + error, "error");
                return;
            }

            safeThis->sendNotification ("Added " + vst3File.getFileName() + " (" + name + ")", "ok");
            safeThis->audioProcessor.notifyPluginLoadFinished();
            safeThis->emitVst3ChainSnapshot();
        },
        pluginId);
}

void BluePrinterWebViewEditor::pickVst3FileAndAdd (const juce::String& chain)
{
    auto start = Vst3Library::getDefaultVst3Folder();
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Add VST3 plugin",
        start,
        "*.vst3",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectFiles;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis, chain](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto result = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (result == juce::File())
        {
            safeThis->sendNotification ("Add plugin cancelled.", "info");
            return;
        }

        safeThis->addVst3FromPath (chain, result);
    });
}
