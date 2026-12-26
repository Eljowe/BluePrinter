#include "WebViewEditor.h"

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

void BluePrinterWebViewEditor::handleExportJamStems()
{
    juce::File start (audioProcessor.getLibraryFolder());
    if (! start.isDirectory())
        start = juce::File::getSpecialLocation (juce::File::userMusicDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser> (
        "Export Jam stems",
        start,
        "",
        true);

    auto flags = juce::FileBrowserComponent::openMode
               | juce::FileBrowserComponent::canSelectDirectories;

    juce::Component::SafePointer<BluePrinterWebViewEditor> safeThis (this);
    activeFileChooser->launchAsync (flags, [safeThis](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr)
            return;
        auto folder = chooser.getResult();
        safeThis->activeFileChooser.reset();
        if (folder == juce::File())
        {
            safeThis->sendNotification ("Export cancelled.", "info");
            return;
        }

        juce::String error;
        const int written = safeThis->audioProcessor.exportJamStemsToFolder (folder, error);
        if (written > 0)
        {
            auto message = "Exported " + juce::String (written) + " Jam stems.";
            if (error.isNotEmpty())
                message << " Some failed: " << error;
            safeThis->sendNotification (message, "info");
        }
        else if (error.isNotEmpty())
        {
            safeThis->sendNotification (error, "error");
        }
    });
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
