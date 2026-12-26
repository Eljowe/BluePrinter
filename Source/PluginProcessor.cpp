/*
  ==============================================================================

    This file contains the basic framework code for a JUCE plugin processor.

  ==============================================================================
*/

#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "WebViewEditor.h"
#include "LooperGridMath.h"
#include "SnippetMath.h"
#include "ClickSynth.h"
#include "MidiClockMath.h"
#include "MeterMath.h"
#include "LoopPlayback.h"
#include "ChainRouting.h"
#include "ChainCpuMath.h"
#include "CaptureCopy.h"
#include "CaptureWrite.h"
#include "PreRollMath.h"
#include "Tuner.h"
#include "ChainPreset.h"
#include "Resampler.h"
#include "SoftClip.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <thread>

//==============================================================================
// Crash diagnostics (per-platform, ADR-0006). Records the chain-restore step
// that is currently running in a fixed buffer (safe to read from a crash
// handler — no heap, no locks). The platform handler below writes it out
// together with a backtrace so a crash inside a hosted VST3 can be attributed
// to the exact step that triggered it: the Windows SEH filter records
// module+offset, the POSIX handler on macOS/Linux records addresses.
namespace
{
    char crashOpBuffer[1024] = "no chain operation in progress";
}

// Built-in tuner (0034). A single worker thread reads the latest window from
// the audio-thread ring and publishes a YIN pitch estimate; it runs only
// while the popover is open. Defined here (before its first use) so the
// unique_ptr teardown in releaseResources sees a complete type.
class BluePrinterAudioProcessor::TunerWorker : public juce::Thread
{
public:
    explicit TunerWorker (BluePrinterAudioProcessor& p)
        : juce::Thread ("BluePrinter tuner"), owner (p) {}

    void run() override
    {
        std::vector<float> window (static_cast<size_t> (tunerWindowSize));
        int idleTicks = 0;

        while (! threadShouldExit())
        {
            if (! owner.tunerSnapshotReady.load (std::memory_order_acquire))
            {
                // The host stopped feeding snapshots (playback stopped /
                // processBlock idle): after ~2 ticks report no pitch rather
                // than republishing a stale reading.
                if (++idleTicks >= 2)
                {
                    owner.tunerFrequency.store (0.0f, std::memory_order_release);
                    owner.tunerConfidence.store (0.0f, std::memory_order_release);
                }
                wait (30);
                continue;
            }

            idleTicks = 0;
            if (owner.tunerSnapshot.size() == static_cast<size_t> (tunerWindowSize))
                std::copy (owner.tunerSnapshot.begin(), owner.tunerSnapshot.end(), window.begin());
            owner.tunerSnapshotReady.store (false, std::memory_order_release);

            const auto reading = Tuner::detectPitch (
                window.data(), tunerWindowSize,
                owner.tunerSampleRate.load (std::memory_order_acquire));
            owner.tunerFrequency.store (reading.frequency, std::memory_order_release);
            owner.tunerConfidence.store (reading.confidence, std::memory_order_release);

            wait (30);
        }
    }

private:
    BluePrinterAudioProcessor& owner;
};

void BluePrinterAudioProcessor::setCrashOp (const char* op, const char* detail)
{
    snprintf (crashOpBuffer, sizeof (crashOpBuffer), "%s%s%s",
              op != nullptr ? op : "?",
              detail != nullptr && detail[0] != 0 ? " " : "",
              detail != nullptr ? detail : "");
}

const char* BluePrinterAudioProcessor::getCrashOp()
{
    return crashOpBuffer;
}

std::atomic<bool> BluePrinterAudioProcessor::devicePrepared { false };

bool BluePrinterAudioProcessor::isDevicePrepared()
{
    return devicePrepared.load (std::memory_order_acquire);
}

//==============================================================================
// Plugin UI apartment (see the class comment in PluginProcessor.h).
// Windows-only: the pump is Win32-specific (the project is Windows-only
// per WebView2; the fallbacks below keep it compiling elsewhere).
#ifdef JUCE_WINDOWS
#include <windows.h>
#endif

PluginUiApartment& getPluginUiApartment()
{
    // Deliberately leaked: the apartment's thread lives for the whole
    // process. Destroying a running juce::Thread at process exit would
    // be UB; the OS reclaims everything when the process dies.
    static PluginUiApartment* const instance = new PluginUiApartment();
    return *instance;
}

PluginUiApartment::PluginUiApartment() : juce::Thread ("Plugin UI Apartment")
{
    startThread();
}

PluginUiApartment::~PluginUiApartment()
{
    // Never reached (process-lifetime singleton); kept for completeness.
}

void PluginUiApartment::post (std::function<void()> fn)
{
    {
        const juce::ScopedLock sl (tasksLock);
        tasks.push_back (std::move (fn));
    }

   #ifdef JUCE_WINDOWS
    // Wake the pump only once the thread's message queue exists (the
    // queue is created by the first user32 call inside run()); before
    // that the thread will simply notice the task when it starts
    // looping. PostThreadMessageW on a queue-less thread fails, so the
    // gate matters.
    if (queueReady.load (std::memory_order_acquire))
        PostThreadMessageW (static_cast<DWORD> (reinterpret_cast<intptr_t> (getThreadId())),
                            WM_APP + 1, 0, 0);
   #endif
}

void PluginUiApartment::run()
{
   #ifdef JUCE_WINDOWS
    // The first user32 call creates this thread's message queue; every
    // window a plugin creates from a task below is owned by this
    // thread and only ever pumped right here.
    MSG msg;
    PeekMessageW (&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
    queueReady.store (true, std::memory_order_release);
   #else
    queueReady.store (true, std::memory_order_release);
   #endif

    for (;;)
    {
        std::function<void()> fn;
        {
            const juce::ScopedLock sl (tasksLock);
            if (! tasks.empty())
            {
                fn = std::move (tasks.front());
                tasks.pop_front();
            }
        }

        if (fn)
        {
            fn();
            continue;
        }

       #ifdef JUCE_WINDOWS
        // Park until a thread message arrives (task wake-ups come as
        // WM_APP+1). Window messages for plugin windows are dispatched
        // here — never by the app's main message loop.
        const DWORD waitResult = MsgWaitForMultipleObjectsEx (0, nullptr, INFINITE,
                                                              QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (waitResult == WAIT_FAILED)
            break;

        while (PeekMessageW (&msg, nullptr, 0, 0, PM_REMOVE))
        {
            if (msg.message == WM_QUIT)
                return;
            TranslateMessage (&msg);
            DispatchMessage (&msg);
        }
       #else
        juce::Thread::sleep (5);
       #endif
    }
}

#ifdef JUCE_WINDOWS
#include <windows.h>
static LONG WINAPI bluePrinterCrashHandler (PEXCEPTION_POINTERS info)
{
    // Only kernel32 calls (no CRT, no heap) so this is safe even on a
    // corrupted heap. Returns CONTINUE_SEARCH so WER still collects its
    // usual crash report on top of ours.
    char appData[MAX_PATH] = { 0 };
    GetEnvironmentVariableA ("APPDATA", appData, sizeof (appData));

    char path[MAX_PATH] = { 0 };
    wsprintfA (path, "%s\\Retrokielto\\crash-info.txt", appData);

    char text[4096] = { 0 };
    int len = wsprintfA (text,
                         "BluePrinter crash diagnostics\n"
                         "Operation: %s\n",
                         BluePrinterAudioProcessor::getCrashOp());

    const auto* addr = static_cast<const unsigned char*> (info->ExceptionRecord->ExceptionAddress);
    HMODULE mod = nullptr;
    char moduleName[MAX_PATH] = { 0 };
    if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            reinterpret_cast<LPCSTR> (addr), &mod) != 0 && mod != nullptr)
    {
        GetModuleFileNameA (mod, moduleName, sizeof (moduleName));
        len += wsprintfA (text + len,
                          "Faulting module: %s\nFault offset: 0x%I64x\n",
                          moduleName,
                          static_cast<unsigned long long> (addr - reinterpret_cast<const unsigned char*> (mod)));
    }
    else
    {
        len += wsprintfA (text + len,
                          "Faulting address: 0x%I64x\n",
                          reinterpret_cast<unsigned long long> (addr));
    }

    len += wsprintfA (text + len, "Backtrace (module, offset):\n");
    void* frames[16] = { nullptr };
    const int frameCount = static_cast<int> (CaptureStackBackTrace (0, 16, frames, nullptr));
    for (int i = 0; i < frameCount; ++i)
    {
        const auto* faddr = static_cast<const unsigned char*> (frames[i]);
        HMODULE fmod = nullptr;
        if (GetModuleHandleExA (GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                                reinterpret_cast<LPCSTR> (faddr), &fmod) != 0 && fmod != nullptr)
        {
            char fname[MAX_PATH] = { 0 };
            GetModuleFileNameA (fmod, fname, sizeof (fname));
            len += wsprintfA (text + len, "  [%02d] %s + 0x%I64x\n",
                              i, fname,
                              static_cast<unsigned long long> (faddr - reinterpret_cast<const unsigned char*> (fmod)));
        }
        else
        {
            len += wsprintfA (text + len, "  [%02d] 0x%I64x\n", i, reinterpret_cast<unsigned long long> (faddr));
        }
    }

    // Rotate before overwriting so a recent crash is not lost when a
    // new one lands (keep the last 3: .txt -> .1 -> .2 -> .3). All
    // kernel32, no heap — safe inside the crash handler.
    {
        char from[MAX_PATH] = { 0 };
        char to[MAX_PATH] = { 0 };
        for (int i = 2; i >= 1; --i)
        {
            wsprintfA (from, "%s\\Retrokielto\\crash-info.%d.txt", appData, i);
            wsprintfA (to,   "%s\\Retrokielto\\crash-info.%d.txt", appData, i + 1);
            MoveFileExA (from, to, MOVEFILE_REPLACE_EXISTING);
        }
        wsprintfA (from, "%s\\Retrokielto\\crash-info.txt", appData);
        wsprintfA (to,   "%s\\Retrokielto\\crash-info.1.txt", appData);
        MoveFileExA (from, to, MOVEFILE_REPLACE_EXISTING);
    }

    HANDLE f = CreateFileA (path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                            CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE)
    {
        DWORD written = 0;
        WriteFile (f, text, static_cast<DWORD> (len), &written, nullptr);
        CloseHandle (f);
    }

    return EXCEPTION_CONTINUE_SEARCH;
}
#endif

//==============================================================================
// Crash diagnostics — macOS/Linux (ADR-0006 / ticket 0043). Windows uses the
// SEH filter above; on POSIX we install SIGSEGV/SIGABRT/SIGILL/SIGFPE/SIGBUS
// handlers that write the same crash-info.txt the RestoreSelfHeal parser
// reads, into the same folder. The handler stays async-signal-safe: only
// open/write/rename/close, backtrace and hand-rolled formatting — no heap, no
// locks, no JUCE. The output folder is resolved once on the message thread at
// startup because the file APIs are not signal-safe.
#if ! JUCE_WINDOWS
 #include <csignal>
 #include <signal.h>
 #include <ctime>
 #include <cstdint>
 #include <fcntl.h>
 #include <unistd.h>

 #if defined (__has_include)
  #if __has_include (<execinfo.h>)
   #include <execinfo.h>
   #define BLUEPRINTER_HAS_POSIX_BACKTRACE 1
  #endif
 #endif
 #ifndef BLUEPRINTER_HAS_POSIX_BACKTRACE
  #define BLUEPRINTER_HAS_POSIX_BACKTRACE 0
 #endif

namespace
{
    char crashDiagnosticsFolder[1024] = { 0 };
    volatile std::sig_atomic_t crashHandlerActive = 0;

    void appendLiteral (char* buf, int& len, const char* text)
    {
        for (const char* p = text; *p != 0 && len < 8180; ++p)
            buf[len++] = *p;
    }

    void appendDecimal (char* buf, int& len, long long value)
    {
        char tmp[24];
        int n = 0;
        const bool negative = value < 0;
        const unsigned long long magnitude = negative
            ? static_cast<unsigned long long> (-value)
            : static_cast<unsigned long long> (value);
        auto v = magnitude;
        do { tmp[n++] = static_cast<char> ('0' + (v % 10)); v /= 10; } while (v != 0);

        if (negative && len < 8180)
            buf[len++] = '-';
        while (n > 0 && len < 8180)
            buf[len++] = tmp[--n];
    }

    void appendHex (char* buf, int& len, unsigned long long value)
    {
        char tmp[16];
        int n = 0;
        do { const int digit = static_cast<int> (value & 0xf);
             tmp[n++] = static_cast<char> (digit < 10 ? '0' + digit : 'a' + (digit - 10));
             value >>= 4; } while (value != 0 && n < 16);

        if (len < 8180) buf[len++] = '0';
        if (len < 8180) buf[len++] = 'x';
        while (n > 0 && len < 8180)
            buf[len++] = tmp[--n];
    }

    bool buildCrashPath (char* dst, const char* suffix)
    {
        int len = 0;
        for (const char* p = crashDiagnosticsFolder; *p != 0 && len < 1000; ++p)
            dst[len++] = *p;
        for (const char* p = suffix; *p != 0 && len < 1099; ++p)
            dst[len++] = *p;
        dst[len] = 0;
        return len > 0;
    }

    void writeAll (int fd, const char* text, int len)
    {
        int written = 0;
        while (written < len)
        {
            const auto n = ::write (fd, text + written, static_cast<size_t> (len - written));
            if (n <= 0)
                break;
            written += static_cast<int> (n);
        }
    }

    void bluePrinterPosixCrashHandler (int sig)
    {
        // Never recurse: a second fault while reporting (or a fault inside the
        // handler) restores the default disposition and lets the OS record its
        // own dump / crash report.
        if (crashHandlerActive != 0)
        {
            ::signal (sig, SIG_DFL);
            ::raise (sig);
            return;
        }
        crashHandlerActive = 1;

        char text[8192];
        int len = 0;

        appendLiteral (text, len, "BluePrinter crash diagnostics\nOperation: ");
        appendLiteral (text, len, BluePrinterAudioProcessor::getCrashOp());
        appendLiteral (text, len, "\nSignal: ");
        appendDecimal (text, len, sig);
        appendLiteral (text, len, "\nTime (unix seconds): ");
        appendDecimal (text, len, static_cast<long long> (::time (nullptr)));

       #if BLUEPRINTER_HAS_POSIX_BACKTRACE
        void* frames[32] = { nullptr };
        const int frameCount = ::backtrace (frames, 32);
        appendLiteral (text, len, "\nBacktrace (addresses):\n");
        for (int i = 0; i < frameCount; ++i)
        {
            appendLiteral (text, len, "  [");
            appendDecimal (text, len, i);
            appendLiteral (text, len, "] ");
            appendHex (text, len, static_cast<unsigned long long> (reinterpret_cast<std::uintptr_t> (frames[i])));
            appendLiteral (text, len, "\n");
        }
       #endif

        // Rotate crash-info.txt -> .1 -> .2 -> .3 before overwriting so the
        // previous crash survives. POSIX rename() replaces atomically.
        char from[1100];
        char to[1100];
        char numbered[32];
        for (int i = 2; i >= 1; --i)
        {
            int n = 0;
            appendLiteral (numbered, n, "/crash-info.");
            appendDecimal (numbered, n, i);
            appendLiteral (numbered, n, ".txt");
            numbered[n] = 0;
            if (! buildCrashPath (from, numbered))
                continue;

            n = 0;
            appendLiteral (numbered, n, "/crash-info.");
            appendDecimal (numbered, n, i + 1);
            appendLiteral (numbered, n, ".txt");
            numbered[n] = 0;
            if (! buildCrashPath (to, numbered))
                continue;

            ::rename (from, to);
        }
        if (buildCrashPath (from, "/crash-info.txt") && buildCrashPath (to, "/crash-info.1.txt"))
            ::rename (from, to);

        char path[1100];
        if (buildCrashPath (path, "/crash-info.txt"))
        {
            const int fd = ::open (path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
            if (fd >= 0)
            {
                writeAll (fd, text, len);
                ::close (fd);
            }
        }

        // Re-raise with the default disposition so the OS still records its
        // regular crash dump / report on top of ours.
        crashHandlerActive = 0;
        ::signal (sig, SIG_DFL);
        ::raise (sig);
    }

    void installPosixCrashHandlers()
    {
        const auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                .getChildFile ("Retrokielto");
        folder.createDirectory();

        const auto fullPath = folder.getFullPathName();
        const auto* utf8 = fullPath.toRawUTF8();
        int len = 0;
        for (int i = 0; utf8[i] != 0 && len < 1023; ++i)
            crashDiagnosticsFolder[len++] = utf8[i];
        crashDiagnosticsFolder[len] = 0;

        const int signals[] = { SIGSEGV, SIGABRT, SIGILL, SIGFPE, SIGBUS };
        for (const int sig : signals)
        {
            struct sigaction action {};
            action.sa_handler = bluePrinterPosixCrashHandler;
            sigemptyset (&action.sa_mask);
            action.sa_flags = SA_RESETHAND;
            ::sigaction (sig, &action, nullptr);
        }
    }
}
#endif

//==============================================================================
BluePrinterAudioProcessor::BluePrinterAudioProcessor()
#ifndef JucePlugin_PreferredChannelConfigurations
     : AudioProcessor (BusesProperties()
                     #if ! JucePlugin_IsMidiEffect
                      #if ! JucePlugin_IsSynth
                       .withInput  ("Input",  juce::AudioChannelSet::create7point1(), true)
                      #endif
                       .withOutput ("Output", juce::AudioChannelSet::create7point1(), true)
                     #endif
                       )
#endif
{
#ifdef JUCE_WINDOWS
    SetUnhandledExceptionFilter (bluePrinterCrashHandler);
#else
    installPosixCrashHandlers();
#endif

    // Restore the non-chain standalone user state at startup: the library
    // folder (which auto-loads snippets) and the snippet colour tag names,
    // and capture the launch-time properties mtime for the crash self-heal
    // freshness anchor. VST3 chain restoration is intentionally deferred
    // until the editor requests it; constructing a third-party plugin in the
    // processor constructor can crash the standalone before the UI is
    // available to report the failing plugin.
    restoreUserState();

    // Reserve both chain lists up front. The audio thread refills
    // blockChains every block and must never allocate; `chains` keeps its
    // capacity through a restore because clearChains() copies instead of
    // moving the vector.
    chains.reserve (static_cast<size_t> (maxChains));
    blockChains.reserve (static_cast<size_t> (maxChains));

    // Plugin delay compensation scratch (0046): sized once so processBlock
    // never resizes them. The delay lines themselves are prepared in
    // prepareToPlay (and by the createChain hook for later chains).
    chainLatencies.assign (static_cast<size_t> (maxChains), 0);
    chainDelays.assign (static_cast<size_t> (maxChains), 0);

    // Chain bundle serialise/apply + chain construction. The prepare hook
    // hands a freshly created chain the live device config (a chain created
    // after the device opened would otherwise prepare its plugins at the
    // 44100/512 defaults); the retire hook keeps the audio thread's
    // snapshot valid while a removed chain is being destroyed.
    chainStatePersistence = std::make_unique<ChainStatePersistence> (
        ChainStatePersistence::Deps {
            chains, chainLock, vst3Library, nextChainId,
            [this] { persistPluginChain(); },
            [this] (PluginChain& chain)
            {
                // Prepare the chain's PDC output line even before the device
                // is prepared (maxDelaySamples is 0 then, so the line is a
                // no-op until prepareToPlay reallocates it with the real cap).
                chain.prepareOutputDelay (juce::jmax (1, juce::jmax (getTotalNumInputChannels(),
                                                                     getTotalNumOutputChannels())),
                                          maxDelaySamples);
                if (isDevicePrepared())
                    chain.prepareToPlay (currentSampleRate, currentBlockSize);
            },
            [this] (std::shared_ptr<PluginChain> chain) { retireChain (std::move (chain)); },
            maxChains });

    // Seed the default chain layout (mirrors the pre-multi-chain
    // behaviour): a MIDI chain that sees the keyboard, and an audio FX
    // chain that doesn't. A saved state replaces these via
    // applyChainState. Restoring the just-loaded state back over the
    // file is prevented by the persistingPluginChain guard in
    // persistPluginChain. (createChain wires the persistence callback
    // on every chain, defaults included.)
    chainStatePersistence->createChain ("MIDI Chain", ChainInputBoth, true, true);
    chainStatePersistence->createChain ("Audio FX Chain", ChainInputBoth, false, true);
}

void BluePrinterAudioProcessor::setChainWantsMidi (const juce::String& chainId, bool enabled)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setWantsMidi (enabled);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    }
}

PluginChain* BluePrinterAudioProcessor::getChainById (const juce::String& chainId) const
{
    const juce::ScopedLock sl (chainLock);
    for (auto& chain : chains)
        if (chain->getChainId() == chainId)
            return chain.get();
    return nullptr;
}

juce::File BluePrinterAudioProcessor::getChainPresetsFolder() const
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Retrokielto")
               .getChildFile ("chain-presets");
}

juce::var BluePrinterAudioProcessor::getChainPresetsSnapshot() const
{
    juce::Array<juce::var> presets;
    const auto folder = getChainPresetsFolder();

    if (folder.isDirectory())
    {
        for (const auto& entry : juce::RangedDirectoryIterator (folder, false, "*.json"))
        {
            const auto file = entry.getFile();
            const auto parsed = juce::JSON::parse (file.loadFileAsString());

            auto name = ChainPreset::getPresetName (parsed);
            if (name.isEmpty())
                name = file.getFileNameWithoutExtension();

            auto* obj = new juce::DynamicObject();
            obj->setProperty ("name", name);
            obj->setProperty ("file", file.getFileNameWithoutExtension());
            presets.add (juce::var (obj));
        }
    }

    std::sort (presets.begin(), presets.end(), [] (const juce::var& a, const juce::var& b)
    {
        return a.getProperty ("name", juce::var()).toString()
                 .compareIgnoreCase (b.getProperty ("name", juce::var()).toString()) < 0;
    });

    return juce::var (presets);
}

bool BluePrinterAudioProcessor::saveChainPreset (const juce::String& chainId,
                                                 const juce::String& presetName,
                                                 bool overwrite, juce::String& outError)
{
    auto* chain = getChainById (chainId);
    if (chain == nullptr)
    {
        outError = "Chain no longer exists.";
        return false;
    }

    if (chain->hasPendingSlots() || isChainRestoreInProgress())
    {
        outError = "Wait for the chain to finish restoring before saving a preset.";
        return false;
    }

    const auto trimmed = presetName.trim();
    if (trimmed.isEmpty())
    {
        outError = "Enter a preset name.";
        return false;
    }

    const auto folder = getChainPresetsFolder();
    const auto created = folder.createDirectory();
    if (created.failed())
    {
        outError = "Could not create the preset folder: " + created.getErrorMessage();
        return false;
    }

    const auto file = folder.getChildFile (ChainPreset::sanitisePresetFileName (trimmed) + ".json");
    if (file.existsAsFile() && ! overwrite)
    {
        // The caller confirms and retries with overwrite = true.
        outError = "exists";
        return false;
    }

    const auto doc = ChainPreset::makeDocument (trimmed, chain->getChainState());
    if (! file.replaceWithText (juce::JSON::toString (doc, false)))
    {
        outError = "Could not write " + file.getFullPathName();
        return false;
    }

    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::renameChainPreset (const juce::String& file,
                                                   const juce::String& newName,
                                                   bool overwrite, juce::String& outError)
{
    const auto trimmed = newName.trim();
    if (trimmed.isEmpty())
    {
        outError = "Enter a preset name.";
        return false;
    }

    const auto folder = getChainPresetsFolder();
    const auto src = folder.getChildFile (ChainPreset::sanitisePresetFileName (file) + ".json");
    if (! src.existsAsFile())
    {
        outError = "Preset not found.";
        return false;
    }

    const auto dst = folder.getChildFile (ChainPreset::sanitisePresetFileName (trimmed) + ".json");
    if (dst.getFullPathName() != src.getFullPathName())
    {
        if (dst.existsAsFile())
        {
            if (! overwrite)
            {
                outError = "exists";
                return false;
            }
            dst.deleteFile();
        }

        if (! src.moveFileTo (dst))
        {
            outError = "Could not rename the preset.";
            return false;
        }
    }

    // Keep the display name inside the document in step with the file name.
    auto parsed = juce::JSON::parse (dst.loadFileAsString());
    if (auto* obj = parsed.getDynamicObject())
    {
        obj->setProperty ("name", trimmed);
        if (! dst.replaceWithText (juce::JSON::toString (parsed, false)))
        {
            outError = "Could not update the preset name.";
            return false;
        }
    }

    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteChainPreset (const juce::String& file, juce::String& outError)
{
    const auto target = getChainPresetsFolder().getChildFile (ChainPreset::sanitisePresetFileName (file) + ".json");
    if (! target.existsAsFile())
    {
        outError = "Preset not found.";
        return false;
    }

    if (! target.deleteFile())
    {
        outError = "Could not delete the preset.";
        return false;
    }

    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::loadChainPreset (const juce::String& chainId,
                                                 const juce::String& file,
                                                 juce::String& outError,
                                                 juce::String& outWarning)
{
    auto* chain = getChainById (chainId);
    if (chain == nullptr)
    {
        outError = "Chain no longer exists.";
        return false;
    }

    if (isChainRestoreInProgress() || chain->hasPendingSlots())
    {
        outError = "This chain is still restoring. Try again in a moment.";
        return false;
    }

    const auto target = getChainPresetsFolder().getChildFile (ChainPreset::sanitisePresetFileName (file) + ".json");
    if (! target.existsAsFile())
    {
        outError = "Preset not found.";
        return false;
    }

    const auto parsed = juce::JSON::parse (target.loadFileAsString());
    const auto validation = ChainPreset::validateDocument (parsed);
    if (! validation.ok)
    {
        outError = "Cannot load preset: " + validation.error;
        return false;
    }
    outWarning = validation.warning;

    const auto payload = ChainPreset::getPayload (parsed);
    auto* src = payload.getDynamicObject();
    if (src == nullptr)
    {
        outError = "Preset has no payload.";
        return false;
    }

    // Pre-filter the slots: drop blocklisted / missing / quarantined files and
    // same-file duplicates, and report them. The deferred driver would skip
    // them anyway, but doing it here gives the user a per-plugin list and
    // keeps the queued (pending) count honest for the Save gate.
    juce::Array<juce::var> keptSlots;
    juce::StringArray skipped;
    juce::StringArray seenPaths;

    if (auto* slots = src->getProperty ("slots").getArray())
    {
        for (const auto& s : *slots)
        {
            auto* slotObj = s.getDynamicObject();
            if (slotObj == nullptr)
                continue;

            const juce::String path = slotObj->getProperty ("path").toString();
            if (path.isEmpty())
                continue;

            const juce::File f (path);
            if (vst3Library.isBlocked (f))
                { skipped.add (f.getFileName() + " (blocked)"); continue; }
            if (isPluginQuarantined (f.getFileName()))
                { skipped.add (f.getFileName() + " (quarantined)"); continue; }
            if (! f.exists())
                { skipped.add (f.getFileName() + " (missing)"); continue; }
            if (seenPaths.contains (path))
                { skipped.add (f.getFileName() + " (duplicate in preset)"); continue; }

            seenPaths.add (path);
            keptSlots.add (s);
        }
    }

    auto* filtered = new juce::DynamicObject();
    filtered->setProperty ("slots", keptSlots);
    for (auto* key : { "volume", "muted", "wantsMidi", "midiChannels" })
        if (src->hasProperty (key))
            filtered->setProperty (key, src->getProperty (key));

    // A preset load is user-initiated, but it uses the same deferred driver as
    // a state restore, so mirror the restore's bookkeeping: pause the driver
    // for the synchronous apply (clear() fires onChanged, which must not echo
    // a momentarily-empty chain into the properties file), then let it pick up
    // the queued slots. The crash marker self-heals the next launch if a
    // plugin dies mid-load; the driver's drain clears it once the slots are
    // in.
    const bool wasRestoring = restoreActive;
    restoreActive = true;
    if (auto* props = getUserState())
        RestoreSelfHeal::setCrashMarker (*props);
    restoreRequestedThisSession = true;

    juce::String applyError;
    chain->applyPresetState (juce::var (filtered), applyError);
    restoreActive = wasRestoring;

    if (! skipped.isEmpty())
    {
        if (outWarning.isNotEmpty()) outWarning += " ";
        outWarning += "Skipped " + juce::String (skipped.size())
                   + " plugin(s): " + skipped.joinIntoString (", ");
    }
    if (applyError.isNotEmpty())
    {
        if (outWarning.isNotEmpty()) outWarning += " ";
        outWarning += applyError;
    }

    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return true;
}

juce::String BluePrinterAudioProcessor::addChain (const juce::String& name,
                                                 int inputMask,
                                                 bool wantsMidi,
                                                 bool recordOnCapture)
{
    // createChain enforces maxChains (and returns nullptr when full).
    auto* chain = chainStatePersistence->createChain (name, inputMask, wantsMidi, recordOnCapture);
    if (chain == nullptr)
        return {};

    persistPluginChain();
    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return chain->getChainId();
}

bool BluePrinterAudioProcessor::removeChain (const juce::String& chainId)
{
    std::shared_ptr<PluginChain> removed;
    {
        const juce::ScopedLock sl (chainLock);
        for (auto it = chains.begin(); it != chains.end(); ++it)
        {
            if ((*it)->getChainId() == chainId)
            {
                removed = std::move (*it);
                chains.erase (it);
                break;
            }
        }
    }

    if (removed == nullptr)
        return false;

    // The chain is retired, NOT destroyed: the audio thread may still be
    // using it (its per-block snapshot holds a shared_ptr). retireChain()
    // closes any open editor windows immediately and hands the chain to the
    // snapshot-refill collector, so the plugins are released on the message
    // thread once the audio thread has dropped the chain from its snapshot.
    retireChain (std::move (removed));
    persistPluginChain();
    listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    return true;
}

void BluePrinterAudioProcessor::retireChain (std::shared_ptr<PluginChain> chain)
{
    if (chain == nullptr)
        return;

    // Close the chain's editor windows now. The chain outlives this call for
    // a few snapshot refills, but a plugin editor window must never outlive
    // the plugin it draws — and a restore can reuse the chain id, so the
    // editor's id-keyed window map would otherwise keep a window attached to
    // a dead instance.
    if (chain->onSlotRemoved)
    {
        const int numSlots = chain->getNumPlugins();
        for (int i = numSlots - 1; i >= 0; --i)
            chain->onSlotRemoved (i);
    }

    RetiredChain retired;
    retired.chain = std::move (chain);
    retired.deadlineGeneration = chainSnapshotGeneration.load (std::memory_order_acquire)
                               + retireGraceRefills;
    retiredChains.push_back (std::move (retired));
}

void BluePrinterAudioProcessor::collectRetiredChains (bool force)
{
    // Retired chains: erase the entries whose deadline has passed (the
    // shared_ptr destructor then frees the chain and its plugins here, on the
    // message thread). Reclamation is driven by successful snapshot refills,
    // never by wall-clock time: the first refill after retirement drops the
    // chain from blockChains while the retired list still owns it, the second
    // confirms, and only then is the retired reference released. If audio is
    // paused the chain is retained (bounded) instead of risking a release
    // while the audio thread still holds it. `force` is only used where the
    // caller cleared blockChains with audio stopped.
    // A chain with an async plugin load still in flight is kept regardless:
    // the loader's apartment task and polling waiter hold a raw pointer to it.
    if (! retiredChains.empty())
    {
        const auto generation = chainSnapshotGeneration.load (std::memory_order_acquire);

        retiredChains.erase (std::remove_if (retiredChains.begin(), retiredChains.end(),
            [generation, force] (const RetiredChain& retired)
            {
                return (force || generation >= retired.deadlineGeneration)
                    && retired.chain != nullptr
                    && ! retired.chain->hasLoadsInFlight();
            }),
            retiredChains.end());
    }

    // Live chains' retired slots follow the same rhythm. The shared_ptrs are
    // copied out first so the (potentially slow) plugin destruction does not
    // hold chainLock — the audio thread's try-lock would otherwise fail and
    // it would run a block on its previous snapshot.
    std::vector<std::shared_ptr<PluginChain>> live;
    {
        const juce::ScopedLock sl (chainLock);
        live = chains;
    }

    for (auto& chain : live)
        chain->collectRetiredSlots (force);
}

void BluePrinterAudioProcessor::publishSongPlaybackSnapshot (std::shared_ptr<SongPlaybackSnapshot> next)
{
    std::shared_ptr<const SongPlaybackSnapshot> previous;
    uint64_t previousPublishedGeneration = 0;
    {
        const juce::ScopedLock sl (songPlaybackLock);
        previous = std::move (songPlaybackSnapshot);
        previousPublishedGeneration = songPlaybackPublishedGeneration;
        songPlaybackSnapshot = std::move (next);
        // Record the refill count this snapshot starts from (still under the
        // lock, so a concurrent audio refill cannot slip between the two).
        songPlaybackPublishedGeneration = songSnapshotGeneration.load (std::memory_order_acquire);
    }

    if (previous == nullptr)
        return;

    // The audio thread refills under the same lock and bumps the generation
    // inside it. If it has not done so since that snapshot became current, it
    // never copied it into blockSongPlayback, so the message thread can drop
    // it right here. This keeps repeated Play/Stop on a paused device bounded
    // (at most the current mix is retained).
    if (songSnapshotGeneration.load (std::memory_order_acquire) == previousPublishedGeneration)
        return;

    RetiredSongPlayback retired;
    retired.snapshot = std::move (previous);
    retired.deadlineGeneration = songSnapshotGeneration.load (std::memory_order_acquire)
                               + retireGraceRefills;
    retiredSongPlaybacks.push_back (std::move (retired));
}

void BluePrinterAudioProcessor::collectRetiredSongPlaybacks (bool force)
{
    // Same generation discipline as retired chains: the first successful
    // refill after retirement drops the snapshot from blockSongPlayback, the
    // second confirms, and only then is the message-thread reference released
    // (freeing the up-to-256 MB mix here, never in processBlock). `force` is
    // only used where prepareToPlay/releaseResources cleared the snapshot with
    // audio stopped.
    if (retiredSongPlaybacks.empty())
        return;

    const auto generation = songSnapshotGeneration.load (std::memory_order_acquire);
    retiredSongPlaybacks.erase (std::remove_if (retiredSongPlaybacks.begin(), retiredSongPlaybacks.end(),
        [generation, force] (const RetiredSongPlayback& retired)
        {
            return force || generation >= retired.deadlineGeneration;
        }),
        retiredSongPlaybacks.end());
}

bool BluePrinterAudioProcessor::renameChain (const juce::String& chainId, const juce::String& name)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setName (name);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainInputs (const juce::String& chainId, uint32_t mask)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setInputMask (mask);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainOutput (const juce::String& chainId, int outputOffset)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setOutputChannelOffset (outputOffset);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainRecordOnCapture (const juce::String& chainId, bool enabled)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setRecordOnCapture (enabled);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainVolume (const juce::String& chainId, float volumeDb)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setVolumeDb (juce::jlimit (-60.0f, 12.0f, volumeDb));
        // No pluginChainChanged notification: the panel tracks the knob
        // optimistically, and a full chain snapshot (which serializes
        // every plugin's state) per drag tick is what made the knob
        // laggy. Persistence is debounced too.
        persistPluginChain();
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainMute (const juce::String& chainId, bool muted)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setMuted (muted);
        // Same as setChainVolume: the toggle is optimistic in the UI.
        persistPluginChain();
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainMonitorSolo (const juce::String& chainId, bool solo)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setMonitorSolo (solo);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainMonitorMute (const juce::String& chainId, bool muted)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setMonitorMuted (muted);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

bool BluePrinterAudioProcessor::setChainMidiChannels (const juce::String& chainId, uint16_t mask)
{
    if (auto* chain = getChainById (chainId))
    {
        chain->setMidiChannelsMask (mask);
        persistPluginChain();
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
        return true;
    }
    return false;
}

BluePrinterAudioProcessor::~BluePrinterAudioProcessor()
{
    // Flag any in-flight detached analysis thread: its callAsync continuation
    // checks this before touching `this` (callAsync runs on the message thread,
    // the same thread as this destructor, so the check is race-free).
    aliveToken->store (false, std::memory_order_release);
    stopTimer();
    // Stop the tuner worker before the members it reads are destroyed.
    stopTunerWorker();
    // Persist any debounced chain change so the very last mutation of a
    // session (e.g. a volume knob drag finished moments before closing)
    // is not lost.
    flushPendingChainPersist();
    // The same for a song edit made within the 500 ms debounce window (0065).
    flushSongPersist();
}

//==============================================================================
const juce::String BluePrinterAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

bool BluePrinterAudioProcessor::acceptsMidi() const
{
   #if JucePlugin_WantsMidiInput
    return true;
   #else
    return false;
   #endif
}

bool BluePrinterAudioProcessor::producesMidi() const
{
   #if JucePlugin_ProducesMidiOutput
    return true;
   #else
    return false;
   #endif
}

bool BluePrinterAudioProcessor::isMidiEffect() const
{
   #if JucePlugin_IsMidiEffect
    return true;
   #else
    return false;
   #endif
}

double BluePrinterAudioProcessor::getTailLengthSeconds() const
{
    // A host query (never called from processBlock). Chains run in PARALLEL
    // off the same input, so the rig's tail is the LONGEST chain tail rather
    // than their sum; inside a chain the slots are serial, so
    // PluginChain::getTailLengthSeconds() sums its slots. The dry path adds
    // nothing, so a transparent rig still reports 0.
    //
    // Without this a host may truncate reverb/amp-sim tails when the plugin
    // is bypassed or removed from the graph.
    double tail = 0.0;

    const juce::ScopedLock sl (chainLock);
    for (const auto& chain : chains)
        if (chain != nullptr)
            tail = juce::jmax (tail, chain->getTailLengthSeconds());

    return tail;
}

int BluePrinterAudioProcessor::getNumPrograms()
{
    return 1;
}

int BluePrinterAudioProcessor::getCurrentProgram()
{
    return 0;
}

void BluePrinterAudioProcessor::setCurrentProgram (int index)
{
    juce::ignoreUnused (index);
}

const juce::String BluePrinterAudioProcessor::getProgramName (int index)
{
    juce::ignoreUnused (index);
    return {};
}

void BluePrinterAudioProcessor::changeProgramName (int index, const juce::String& newName)
{
    juce::ignoreUnused (index, newName);
}

//==============================================================================
void BluePrinterAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    // A device change invalidates any in-flight song capture/playback.
    songCapture.cancel();
    songPlaying.store (false, std::memory_order_release);
    {
        const juce::ScopedLock sl (songPlaybackLock);
        songPlaybackSnapshot.reset();
        blockSongPlayback.reset();
    }
    retiredSongPlaybacks.clear();
    blockSongRunGeneration = 0;
    songPlayPos.store (0, std::memory_order_release);
    // The real device configuration is now known; plugin loads from
    // here on eagerly prepare with the actual values (see
    // isDevicePrepared in the header).
    devicePrepared.store (true, std::memory_order_release);

    const int inChannels      = juce::jmax (1, getTotalNumInputChannels());
    const int outChannels     = juce::jmax (1, getTotalNumOutputChannels());
    // Always keep at least 2 internal scratch channels so mono interfaces
    // (1-in / 1-out) can still host stereo VST3 plugins without clipping a
    // channel or triggering assertions; per-slot adaptation handles the rest.
    const int scratchChannels = juce::jmax (2, juce::jmax (inChannels, outChannels));
    const int recordChannels  = juce::jmin (2, scratchChannels);
    const auto maxSamples = static_cast<int> (sampleRate * maxRecordingSeconds);

    recordBuffer = std::make_unique<juce::AudioBuffer<float>> (recordChannels, maxSamples);
    recordBuffer->clear();
    dryRecordBuffer = std::make_unique<juce::AudioBuffer<float>> (recordChannels, maxSamples);
    dryRecordBuffer->clear();
    disarmDryCapture();
    maxRecordSamples = maxSamples;
    takeRecorder.resetWritePos();

    // Audio is stopped: drop the audio-thread playback snapshot and release
    // any retired snippets (their deadlines are meaningless once the
    // generation counter is reset below).
    {
        const juce::ScopedLock sl (playbackLock);
        audioPlaybackSnippet.reset();
        retiredPlaybackSnippets.clear();
    }

    // Per-block scratch buffers for the chain routing — see the
    // member comments. chainInputBuffer holds the pristine dry input,
    // while chainScratchBuffer / recordingMixBuffer are sized to the
    // wider of the input/output bus so an asymmetric layout (e.g.
    // 1-in / 2-out) still processes and records stereo.
    chainInputBuffer.setSize (inChannels, samplesPerBlock, false, false, true);
    chainScratchBuffer.setSize (scratchChannels, samplesPerBlock, false, false, true);
    recordingMixBuffer.setSize (scratchChannels, samplesPerBlock, false, false, true);

    // Audio-thread snapshot: reserved for the maximum chain count so the
    // per-block refill can never allocate. Clearing here also drops any
    // reference the audio thread held before this (no audio runs during
    // prepareToPlay); the forced collection then frees chains whose
    // generation deadline is meaningless now that the snapshot is gone, so a
    // stopped device never retains them indefinitely.
    blockChains.clear();
    blockChains.reserve (static_cast<size_t> (maxChains));

    // Plugin delay compensation (0046). Cap the alignment delay at 500 ms of
    // the session rate; the dry line and the per-chain lines are preallocated
    // here (audio is stopped). The latency scratch vectors are sized to
    // maxChains so the audio thread's per-block pass never allocates.
    maxDelaySamples = juce::jmax (1, static_cast<int> (sampleRate * 0.5));
    dryDelay.prepare (juce::jmax (1, juce::jmax (getTotalNumInputChannels(), getTotalNumOutputChannels())), maxDelaySamples);
    chainLatencies.assign (static_cast<size_t> (maxChains), 0);
    chainDelays.assign (static_cast<size_t> (maxChains), 0);
    effectiveLatencySamples.store (0, std::memory_order_release);
    captureLatency = 0;
    wasCaptureActive = false;
    takeCaptureSkipRemaining.store (0, std::memory_order_release);
    loopCaptureSkipRemaining.store (0, std::memory_order_release);

    // Per-chain MIDI copies: sized for the per-block byte budget so the
    // audio thread's bounded copy loop never reallocates.
    chainMidiScratch.ensureSize (static_cast<size_t> (maxChainMidiBytes));
    chainMidiFiltered.ensureSize (static_cast<size_t> (maxChainMidiBytes));
    midiFilterScratch.ensureSize (static_cast<size_t> (maxChainMidiBytes));
    chunkMidiIn.ensureSize (2048);
    chunkMidiOut.ensureSize (2048);

    // Tuner analysis window: a plain single-producer ring, preallocated so
    // the audio thread never allocates (0034). Stop the worker first in case
    // the host re-prepares while the popover is open, then restart it.
    const bool tunerWasOpen = tunerOpen.load (std::memory_order_acquire);
    stopTunerWorker();
    tunerRing.assign (static_cast<size_t> (tunerRingSize), 0.0f);
    tunerSnapshot.assign (static_cast<size_t> (tunerWindowSize), 0.0f);
    tunerSnapshotReady.store (false, std::memory_order_release);
    tunerRingWrite.store (0, std::memory_order_release);
    tunerSampleRate.store (sampleRate, std::memory_order_release);
    if (tunerWasOpen)
        startTunerWorker();

    currentSampleRate = sampleRate;
    currentBlockSize  = samplesPerBlock;
    preparedBlockSize = juce::jmax (1, samplesPerBlock);
    melodyPlayer.prepare (sampleRate);
    jamLooper.prepare (sampleRate, 32);
    loopCrossfadeSamples = juce::jlimit (1, 256, static_cast<int> (sampleRate * 0.003));

    // Hand the new rate/block size to every chain so all loaded
    // plugins are prepared with the right values.
    {
        const juce::ScopedLock sl (chainLock);
        for (auto& chain : chains)
        {
            chain->prepareToPlay (sampleRate, samplesPerBlock);
            chain->prepareOutputDelay (scratchChannels, maxDelaySamples);
        }
    }

    // Audio is stopped and blockChains was cleared above: a retired chain's
    // snapshot deadline can never be reached while the device is stopped, so
    // collect it now (same for the chains' retired slots, which their own
    // prepareToPlay has already released).
    collectRetiredChains (true);

    // Synthesize the metronome clicks from the current click
    // parameters. Two distinct sounds, rendered on the message thread
    // and read-only on the audio thread:
    //   - clickBuffer:      the normal beat tick (clickPitch, snappy)
    //   - accentClickBuffer: the first beat of each bar
    //     (clickAccentPitch, louder, slightly longer)
    // Both are short percussive bursts. A 2 ms linear attack ramp
    // starts at zero so the mix-in doesn't pop at the beat boundary; a
    // fast exponential decay plus a 2 ms tail fade end the sound
    // smoothly; a low-level deterministic noise transient during the
    // first few ms gives it the woodblock "tick" attack.
    resynthesizeClicks();

    // Audio is stopped here: publish the fresh click buffers straight into the
    // audio-thread snapshot and release any retired ones immediately.
    {
        const juce::ScopedLock sl (clickBufferLock);
        audioClickBuffer       = clickBuffer;
        audioAccentClickBuffer = accentClickBuffer;
        audioSubClickBuffer    = subClickBuffer;
    }
    retiredClickBuffers.clear();
    audioBlockGeneration.store (0, std::memory_order_release);

    startTimerHz (transportTimerHz);
}

void BluePrinterAudioProcessor::releaseResources()
{
    songCapture.cancel();
    songPlaying.store (false, std::memory_order_release);
    {
        const juce::ScopedLock sl (songPlaybackLock);
        songPlaybackSnapshot.reset();
        blockSongPlayback.reset();
    }
    retiredSongPlaybacks.clear();
    blockSongRunGeneration = 0;
    songPlayPos.store (0, std::memory_order_release);
    stopTimer();

    // Stop the tuner analysis worker (0034) before the buffers it reads.
    stopTunerWorker();
    // Flush the debounced chain save; the 30 Hz timer that would do it
    // is being stopped and the host may tear the plugin down.
    flushPendingChainPersist();
    flushTagNamePersist();
    flushSongPersist();
    // Song rehearsal (0066) is session-only: a stopped device must not leave
    // a runaway click behind.
    clearPracticeRunning();

    takeRecorder.cancelCountIn();
    transportPosition.store (0, std::memory_order_release);
    if (takeRecorder.isRecordingRequested())
        stopRecording();
    if (playbackActive.load())
        stopPlayback();

    // Finalise any in-flight recording so the take isn't lost when the host
    // tears the plugin down. The audio thread is no longer running at this
    // point, so it's safe to copy the buffer here.
    if (takeRecorder.getWritePos() > 0)
    {
        takeRecorder.requestFinalize();
        finalizeRecordingOnMessageThread();
    }

    recordBuffer.reset();
    maxRecordSamples = 0;
    takeRecorder.resetWritePos();
    {
        const juce::ScopedLock sl (playbackLock);
        audioPlaybackSnippet.reset();
        playbackSnippet.reset();
        retiredPlaybackSnippets.clear();
    }

    {
        const juce::ScopedLock sl (chainLock);
        for (auto& chain : chains)
        {
            chain->releaseResources();
            chain->releaseOutputDelay();
        }
    }

    // Plugin delay compensation (0046): free the dry line and reset the
    // capture cursor offsets (audio is stopped).
    dryDelay.release();
    maxDelaySamples = 0;
    effectiveLatencySamples.store (0, std::memory_order_release);
    captureLatency = 0;
    wasCaptureActive = false;
    takeCaptureSkipRemaining.store (0, std::memory_order_release);
    loopCaptureSkipRemaining.store (0, std::memory_order_release);

    // Audio is stopped: drop the snapshot so it can't keep a retired chain
    // alive, then release the retired chains (their deadlines can never be
    // reached while no audio runs).
    blockChains.clear();
    collectRetiredChains (true);

    {
        const juce::ScopedLock sl (clickBufferLock);
        clickBuffer.reset();
        accentClickBuffer.reset();
        subClickBuffer.reset();
        audioClickBuffer.reset();
        audioAccentClickBuffer.reset();
        audioSubClickBuffer.reset();
    }
    retiredClickBuffers.clear();
    metronomePlayer.reset();
}

#ifndef JucePlugin_PreferredChannelConfigurations
bool BluePrinterAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
  #if JucePlugin_IsMidiEffect
    juce::ignoreUnused (layouts);
    return true;
  #else
    // Accept any layout with 1..8 input and 1..8 output channels, with
    // the two counts independent. Chains only route INPUT channels, so
    // the input width alone decides how many per-chain input chips the
    // UI shows; the output count is the monitor width a DAW/interface
    // provides. Tying them together (numOut == numIn) forced a 4-in
    // user to also run 4 outputs, and let an output-only change fake
    // extra (silent) input channels via the layout fallback.
    // 7.1 (8ch) is the declared default on both buses: the standalone's
    // Audio/MIDI Settings derives its max channels from the bus default
    // and caps active stereo pairs at half that, so a narrow (stereo/quad)
    // default hid extra inputs — e.g. an aggregated ASIO device's 3rd+
    // pair.
    const auto inSet  = layouts.getMainInputChannelSet();
    const auto outSet = layouts.getMainOutputChannelSet();

    if (inSet == juce::AudioChannelSet::disabled() || outSet == juce::AudioChannelSet::disabled())
        return false;

    const int numIn  = inSet.size();
    const int numOut = outSet.size();
    if (numIn < 1 || numIn > ChainRouting::maxBusChannels
        || numOut < 1 || numOut > ChainRouting::maxBusChannels)
        return false;

    return true;
  #endif
}
#endif

void BluePrinterAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                              juce::MidiBuffer& midiMessages)
{
    const int totalSamples = buffer.getNumSamples();

    // Fast path: the host block already fits the prepared scratch size —
    // run the body directly with zero chunking overhead.
    if (totalSamples <= preparedBlockSize)
    {
        processBlockChunk (buffer, midiMessages);
        return;
    }

    // Oversized host block (C6): some hosts/standalones hand the plugin a
    // block larger than prepareToPlay's samplesPerBlock (e.g. an offline
    // bounce or a device that ignores the prepared size). The scratch
    // buffers are only preparedBlockSize wide, so split the block into
    // preparedBlockSize chunks over non-allocating slice views of the same
    // channel memory, remapping the chunk's MIDI to/from the chunk-local
    // timeline.
    const int numChannels = buffer.getNumChannels();
    const int viewChannels = juce::jmin (numChannels, 16);
    float* channelPtrs[16];

    // Accumulate the reassembled timeline (each chunk's original input
    // events re-added plus any events the chunk produced) here, then swap
    // into the host buffer at the end so we never mutate mid-iteration.
    chunkMidiOut.clear();

    for (int offset = 0; offset < totalSamples; )
    {
        const int chunkSize = juce::jmin (preparedBlockSize, totalSamples - offset);

        for (int ch = 0; ch < viewChannels; ++ch)
            channelPtrs[ch] = buffer.getWritePointer (ch, offset);

        // Slice this chunk's input MIDI, shifting timestamps by -offset.
        chunkMidiIn.clear();
        for (const auto metadata : midiMessages)
        {
            const int pos = metadata.samplePosition;
            if (pos >= offset && pos < offset + chunkSize)
                chunkMidiIn.addEvent (metadata.getMessage(), pos - offset);
        }

        juce::AudioBuffer<float> chunkBuffer (channelPtrs, viewChannels, chunkSize);
        processBlockChunk (chunkBuffer, chunkMidiIn);

        // Re-add the chunk's events (its original input plus any the chunk
        // produced: clock, start/stop) on the original timeline.
        for (const auto metadata : chunkMidiIn)
            chunkMidiOut.addEvent (metadata.getMessage(), metadata.samplePosition + offset);

        offset += chunkSize;
    }

    midiMessages.swapWith (chunkMidiOut);
}

void BluePrinterAudioProcessor::processBlockChunk (juce::AudioBuffer<float>& buffer,
                                                   juce::MidiBuffer& midiMessages)
{
    juce::ScopedNoDenormals noDenormals;

    // Refresh the audio-thread click-buffer snapshot (never blocks). The
    // message thread swaps the live buffers under clickBufferLock; keeping our
    // own copies here means a resynth can't yank a buffer mid-render.
    if (clickBufferLock.tryEnter())
    {
        audioClickBuffer       = clickBuffer;
        audioAccentClickBuffer = accentClickBuffer;
        audioSubClickBuffer    = subClickBuffer;
        clickBufferLock.exit();
    }
    // Advances once per audio block so retired click buffers can be reclaimed
    // on the message thread (two-generation grace, like the chain snapshots).
    audioBlockGeneration.fetch_add (1, std::memory_order_release);

    const int numSamples = buffer.getNumSamples();
    const int numChannels = buffer.getNumChannels();

    // Where the metronome beat clock starts this block. The transport
    // steps (count-in / recording / looper) advance it below; if none
    // of them run but the MIDI clock is enabled, we advance it
    // ourselves so the clock free-runs without recording.
    const int64_t blockStartMetronomePos = metronomePosition.load (std::memory_order_acquire);
    // Set when any step below advances the beat clock this block, so the
    // count-in-into-capture transition (two drivers fire back-to-back in
    // the same block) advances exactly once per block.
    bool clockAdvancedThisBlock = false;

    // Tempo + meter context for the metronome player, read once per block.
    const auto meter = currentTimeSignature();
    metronomePlayer.setContext (currentSampleRate,
                                bpm.load (std::memory_order_acquire),
                                meter.beatsPerBar,
                                meter.beatUnit,
                                clickSubdivision.load (std::memory_order_acquire),
                                clickAccentMask.load (std::memory_order_acquire),
                                juce::Decibels::decibelsToGain (
                                    clickLevel.load (std::memory_order_acquire), -60.0f));

    // Clear any output-only channels beyond the input bus: the host may
    // hand us a wider buffer than the input bus (e.g. 1-in / 2-out), and
    // those channels must start silent rather than passing uninitialised
    // host garbage through to the output.
    const int totalIn = getTotalNumInputChannels();
    for (int ch = totalIn; ch < numChannels; ++ch)
        buffer.clear (ch, 0, numSamples);

    // Apply the input trim (the record level). This is the post-DSP
    // signal we want to record and the pass-through signal when nothing
    // else is happening. The parameter is stored in dB. Only the input
    // channels carry signal here; output-only channels were just cleared.
    const auto inputGain = juce::Decibels::decibelsToGain (
        apvts.getRawParameterValue ("Gain")->load());
    const int gainChannels = juce::jmin (totalIn, numChannels);
    for (int channel = 0; channel < gainChannels; ++channel)
        buffer.applyGain (channel, 0, numSamples, inputGain);

    // 1. Snapshot the chain list so a message-thread add/remove mid-block
    //    can't invalidate our iteration. tryEnter: never block the audio
    //    thread on a chain mutation. If the lock is busy (a chain is being
    //    added/removed/restored right now) the previous block's snapshot is
    //    reused — it stays valid because its shared_ptrs keep those chains
    //    alive even after they were removed from `chains` (removal only
    //    retires them). The vector is reserved to maxChains, so filling it
    //    never allocates.
    if (chainLock.tryEnter())
    {
        blockChains.clear();
        for (auto& chain : chains)
        {
            if (static_cast<int> (blockChains.size()) >= maxChains)
                break;
            blockChains.push_back (chain);
        }
        chainLock.exit();

        // Publish the refill only after the snapshot was actually rebuilt
        // (not on a failed try-lock, and not per block): retired chains are
        // released once this has advanced past their deadline, so a reused
        // snapshot never counts as progress.
        chainSnapshotGeneration.fetch_add (1, std::memory_order_release);
    }

    // 1a-midi. Universal MIDI footswitch Learn & auto-consume (0070/0071).
    // Matched footswitch messages are stripped before any synth chain sees
    // them; triggered actions are queued lock-free for timerCallback().
    midiControllerMap.processMidiBuffer (midiMessages, midiFilterScratch);

    // Snapshot the pre-rendered song mix for this block. Same try-lock
    // discipline as the chain snapshot: never block the audio thread; a
    // busy lock keeps the previous block's snapshot (its shared_ptr keeps it
    // alive even if the message thread has replaced it). The generation bump
    // happens inside the lock and only on a successful refill, so a retired
    // mix is not released until the audio thread has replaced its snapshot.
    if (songPlaybackLock.tryEnter())
    {
        blockSongPlayback = songPlaybackSnapshot;
        songSnapshotGeneration.fetch_add (1, std::memory_order_release);
        songPlaybackLock.exit();
    }

    // 1b. Plugin delay compensation (0046). Per chain, read the active
    //    latency of its loaded, non-bypassed slots. A hard-muted chain
    //    contributes 0 so it raises neither L nor the print (monitor solo /
    //    monitor-mute are monitor-only and never change L). computeInto
    //    reuses the preallocated chainDelays vector, so nothing allocates
    //    here. The refresh takes the chain's slot lock only when it is free;
    //    on contention it returns the value processBlock cached.
    int newLatency = 0;
    {
        const int chainCount = static_cast<int> (blockChains.size());
        const int latencyCount = juce::jmin (chainCount,
                                             static_cast<int> (chainLatencies.size()));

        for (int i = 0; i < latencyCount; ++i)
        {
            auto* chain = blockChains[static_cast<size_t> (i)].get();
            const int latency = chain->refreshActiveLatencySamples();
            chainLatencies[static_cast<size_t> (i)] =
                (! chain->isMuted() && chain->hasActivePlugins()) ? latency : 0;
        }
        // A removed chain must not leave a stale latency behind.
        for (int i = latencyCount; i < static_cast<int> (chainLatencies.size()); ++i)
            chainLatencies[static_cast<size_t> (i)] = 0;

        bool clamped = false;
        newLatency = DelayCompensation::computeInto (chainLatencies,
                                                     maxDelaySamples,
                                                     chainDelays,
                                                     clamped);

        // The cap warning is raised once per session from the audio thread;
        // the editor's timer turns it into the existing toast (no new bridge
        // event). maxDelaySamples is 0 only before the device is prepared
        // (where there is nothing to clamp yet), so don't warn then.
        if (clamped && maxDelaySamples > 0
            && ! latencyCapWarningIssued.exchange (true, std::memory_order_acq_rel))
            latencyCapWarningPending.store (true, std::memory_order_release);

        // Latch L for the whole capture (count-in included): a plugin latency
        // change mid-capture must not move the print's alignment. The pending
        // new L applies once the capture ends. The capture cursor offset
        // below uses the same latched value.
        const bool captureActive = takeRecorder.isActive() || looper.isActive() || songCapture.isActive();
        if (captureActive && ! wasCaptureActive)
        {
            captureLatency = newLatency;
            if (takeRecorder.isActive())
                takeCaptureSkipRemaining.store (captureLatency,
                                                std::memory_order_release);
            if (looper.isActive())
                loopCaptureSkipRemaining.store (captureLatency,
                                                std::memory_order_release);
        }
        else if (! captureActive)
        {
            captureLatency = newLatency;
        }
        wasCaptureActive = captureActive;

        effectiveLatencySamples.store (captureActive ? captureLatency : newLatency,
                                       std::memory_order_release);
    }

    const int effectiveLatency = effectiveLatencySamples.load (std::memory_order_acquire);

    // While a capture is active and a plugin latency changed underneath it,
    // the uniform L is latched but chainDelays was computed from the new L.
    // Shift every chain delay by the same delta (chainDelays[i] = newL -
    // lat_i, so + delta = effectiveL - lat_i) so the chains still line up
    // with the dry path. Bounded, allocation-free.
    if (effectiveLatency != newLatency)
    {
        const int delta = effectiveLatency - newLatency;
        for (auto& chainDelay : chainDelays)
            chainDelay = juce::jmax (0, chainDelay + delta);
    }

    // Capture cursor offset (0046): the print is delayed by L, so a capture
    // skips the first L frames of the delayed mix to start on the armed
    // downbeat. `*Frames` is the count to write AFTER the skip. The counters
    // are only consumed by a capture that is actually writing.
    const int takeSkip = takeRecorder.isRecordingRequested()
        ? static_cast<int> (juce::jlimit<int64_t> (
              0, numSamples, takeCaptureSkipRemaining.load (std::memory_order_acquire)))
        : 0;
    const int loopSkip = looper.isCaptureArmed()
        ? static_cast<int> (juce::jlimit<int64_t> (
              0, numSamples, loopCaptureSkipRemaining.load (std::memory_order_acquire)))
        : 0;
    const int takeFrames = numSamples - takeSkip;
    const int loopFrames = numSamples - loopSkip;

    // 1c. Pristine dry-input snapshot. Every chain copies its selected
    //    channels from this buffer, so chains are fully parallel —
    //    chain N can never hear chain M's output. It stays undelayed for the
    //    chains, the input meter and the tuner.
    {
        const int dryCh = juce::jmin (numChannels, chainInputBuffer.getNumChannels());
        for (int ch = 0; ch < dryCh; ++ch)
            chainInputBuffer.copyFrom (ch, 0, buffer, ch, 0, numSamples);
    }

    // 1c-dry. Companion dry (DI) capture (0069): tap pristine undelayed
    //    chainInputBuffer on fresh take, loop, and song captures. Starts at
    //    t = 0 (matching the wet capture after its L-sample PDC skip), so
    //    wet and dry align sample-for-sample with zero extra delay line.
    if (dryCaptureArmed.load (std::memory_order_acquire) && dryRecordBuffer != nullptr)
    {
        const bool activeFresh =
            (takeRecorder.isRecordingRequested() && ! takeRecorder.isOverdubCapture())
            || (looper.isCaptureArmed() && ! looper.isOverdubCapture())
            || songCapture.isCaptureArmed();
        if (activeFresh && recordLock.tryEnter())
        {
            const auto pos = dryWritePos.load (std::memory_order_acquire);
            const auto next = CaptureWrite::write (*dryRecordBuffer, pos, chainInputBuffer,
                                                   numSamples, maxRecordSamples, 0);
            dryWritePos.store (next, std::memory_order_release);
            recordLock.exit();
        }
    }

    // 1d. Scale the direct dry pass-through, then delay it by L so it lines
    //    up with the compensated chains in the monitor and the print. The
    //    chains already have the full input in chainInputBuffer, so this only
    //    controls how much raw dry is heard and printed — at the minimum the
    //    dry is gone and only the chains are audible (and captured).
    const float dryGain = juce::Decibels::decibelsToGain (
        dryLevel.load (std::memory_order_acquire));
    for (int ch = 0; ch < numChannels; ++ch)
        buffer.applyGain (ch, 0, numSamples, dryGain);

    dryDelay.setDelay (effectiveLatency);
    dryDelay.process (buffer, numSamples);

    // 2. Run the chains in parallel. Every chain gets its own scratch
    //    copy of the input channels it selected, processes it in place,
    //    and its output is summed into the main buffer alongside the
    //    dry signal (scaled by the chain's volume, unless muted).
    //    Chains read from chainInputBuffer — a pristine snapshot of the
    //    post-gain input taken above — never from the accumulating mix,
    //    so one chain can never process another chain's output.
    //    Each chain also gets its own copy of the MIDI buffer (filtered
    //    to the chain's MIDI channel selection), so notes can't leak
    //    between chains, and the host's output MIDI stays as the raw
    //    input. recordingMixBuffer starts as the aligned (delayed) dry
    //    pass-through and accumulates only the chains whose record toggle
    //    is on — that is what captures (take recorder + looper) record.
    recordingMixBuffer.clear();
    {
        const int mixCh = juce::jmin (numChannels, recordingMixBuffer.getNumChannels());
        for (int ch = 0; ch < mixCh; ++ch)
            recordingMixBuffer.copyFrom (ch, 0, buffer, ch, 0, numSamples);
    }

    // 2a. Stem capture (0038). While a fresh take or loop capture runs,
    //     tap the aligned dry pass-through and each record-on-capture
    //     chain's delayed post-volume output into its own preallocated,
    //     sample-aligned buffer. The write position mirrors the capture
    //     buffer's (module) cursor, so stems stay frame-aligned with the
    //     captured mix; the dry stem is the delayed dry with unity gain
    //     (Dry is already applied). Overdub layers are not stemmed. Monitor
    //     solo/mute and the master Output never apply — stems follow the
    //     capture bus only.
    int64_t stemPos = -1;
    int stemFrames = 0;
    int stemSkip = 0;
    if (stemCapture.isArmed() && captureStemsEnabled.load (std::memory_order_acquire))
    {
        if (takeRecorder.isRecordingRequested() && ! takeRecorder.isOverdubCapture())
        {
            stemPos = takeRecorder.getWritePos();
            stemFrames = takeFrames;
            stemSkip = takeSkip;
        }
        else if (looper.isCaptureArmed() && ! looper.isOverdubCapture())
        {
            stemPos = looper.getLength();
            stemFrames = loopFrames;
            stemSkip = loopSkip;
        }
    }
    if (stemPos >= 0)
        stemCapture.writeStem (0, buffer, stemPos, 1.0f, stemFrames, stemSkip);

    // Monitor solo: if any chain is soloed, the monitor mix becomes only
    // the soloed chains, and the direct dry pass-through (already in
    // buffer) is muted for true isolation. The capture was built from the
    // aligned sources above, so it is untouched — solo/monitor-mute are
    // monitoring-only.
    // Jam Mode StepSequencer (0074): advance sample-accurately before chains
    // run so Chain-targeted notes inject into the target chain's MIDI buffer
    // and MidiOut-targeted notes queue lock-free to hardware.
    jamPendingNoteCount = 0;
    const bool jamIsRunning = jamRunning.load (std::memory_order_acquire);
    const int64_t jamBlockStartPos = jamSamplePos.load (std::memory_order_acquire);
    auto dispatchSeqEvent = [this] (const StepSequencer::NoteEvent& ev, const juce::String& targetChainId)
    {
        if (ev.targetKind == StepSequencer::TargetKind::MidiOut)
        {
            if (ev.isNoteOn)
                midiClockOutput.sendNoteOn (ev.midiChannel, ev.note, ev.velocity);
            else
                midiClockOutput.sendNoteOff (ev.midiChannel, ev.note);
        }
        else if (jamPendingNoteCount < maxPendingSeqNotes)
        {
            auto& dst = jamPendingNotes[static_cast<size_t> (jamPendingNoteCount++)];
            dst.laneIndex    = ev.laneIndex;
            dst.midiChannel  = ev.midiChannel;
            dst.note         = ev.note;
            dst.velocity     = ev.velocity;
            dst.isNoteOn     = ev.isNoteOn;
            dst.sampleOffset = ev.sampleOffset;
            targetChainId.copyToUTF8 (dst.chainId, sizeof (dst.chainId));
        }
    };
    if (jamIsRunning)
    {
        // Capture live MIDI keyboard notes into any record-armed Jam lane (0077).
        if (! midiMessages.isEmpty())
            stepSequencer.captureLiveMidi (midiMessages, jamBlockStartPos, numSamples,
                                           currentSampleRate,
                                           static_cast<double> (bpm.load (std::memory_order_acquire)));

        stepSequencer.advanceBlock (
            jamBlockStartPos, numSamples, currentSampleRate,
            static_cast<double> (bpm.load (std::memory_order_acquire)),
            dispatchSeqEvent);
    }
    else
    {
        // Keep audio snapshot fresh and flush any hanging notes while stopped
        // so pressing Start always fires Step 0 on the very first block.
        stepSequencer.advanceBlock (0, 0, currentSampleRate,
                                    static_cast<double> (bpm.load (std::memory_order_acquire)),
                                    dispatchSeqEvent);
    }
    // Always process one-shot note audition even when clock is stopped.
    stepSequencer.processPreview (numSamples, currentSampleRate, dispatchSeqEvent);

    bool soloActive = false;
    for (auto& chain : blockChains)
        if (chain->isMonitorSolo())
            soloActive = true;
    if (soloActive)
        buffer.clear();

    for (int chainIndex = 0; chainIndex < static_cast<int> (blockChains.size()); ++chainIndex)
    {
        auto* chain = blockChains[static_cast<size_t> (chainIndex)].get();

        // A chain with no active plugins is transparent: its scratch
        // would merely hold a copy of the dry input, so summing it
        // back into the mix would double (or triple) the dry signal.
        // Skip it entirely.
        if (! chain->hasActivePlugins())
        {
            chain->outputLevel.store (0.0f, std::memory_order_release);
            chain->outputPeak.store  (0.0f, std::memory_order_release);
            // No stale cost readout: an emptied or fully bypassed chain
            // reports 0% and no latency until it does work again.
            chain->cpuFraction.store (0.0f, std::memory_order_release);
            // Park the alignment line at delay 0 (a change clears any stale
            // history) so re-activating the chain starts from a clean line.
            chain->applyOutputDelay (chainScratchBuffer, numSamples, 0);
            continue;
        }

        ChainRouting::copyInputChannels (chainScratchBuffer, chainInputBuffer,
                                         chain->getInputMask(), numChannels, numSamples,
                                         /*centerMono=*/ true);

        // Per-chain MIDI copy so one chain's generated notes can't leak
        // into another. Copying event by event into the member's existing,
        // ensureSize'd storage, bounded by BOTH the event count and the byte
        // budget (an event costs its data bytes + 6 for the time/size
        // header), so no allocation can happen here — an event that would
        // exceed either budget is skipped. Assigning the MidiBuffer outright
        // would reallocate whenever the host block is denser than the scratch.
        // The chain's MIDI channel filter is applied here too.
        chainMidiScratch.clear();
        {
            int copied = 0;
            int bytes  = 0;
            for (const auto metadata : midiMessages)
            {
                const int cost = metadata.numBytes + 6;

                if (copied >= maxChainMidiEvents || bytes + cost > maxChainMidiBytes)
                    continue;

                chainMidiScratch.addEvent (metadata.getMessage(), metadata.samplePosition);
                ++copied;
                bytes += cost;
            }
        }

        juce::MidiBuffer* midiForChain = &chainMidiScratch;
        const uint16_t midiMask = chain->getMidiChannelsMask();
        if (midiMask != 0xFFFF)
        {
            chainMidiFiltered.clear();
            int copied = 0;
            int bytes  = 0;
            for (const auto metadata : chainMidiScratch)
            {
                const int cost = metadata.numBytes + 6;
                if (copied >= maxChainMidiEvents || bytes + cost > maxChainMidiBytes)
                    continue;

                const auto message = metadata.getMessage();
                if (! chain->acceptsMidiChannel (message.getChannel()))
                    continue;

                chainMidiFiltered.addEvent (message, metadata.samplePosition);
                ++copied;
                bytes += cost;
            }
            midiForChain = &chainMidiFiltered;
        }
        const auto chainStartTicks = juce::Time::getHighResolutionTicks();
        // Inject any Jam Mode StepSequencer notes targeting this chain.
        if (jamPendingNoteCount > 0)
        {
            const auto& cid = chain->getChainId();
            for (int n = 0; n < jamPendingNoteCount; ++n)
            {
                const auto& pn = jamPendingNotes[static_cast<size_t> (n)];
                if (cid == pn.chainId)
                {
                    const auto msg = pn.isNoteOn
                        ? juce::MidiMessage::noteOn (pn.midiChannel, pn.note,
                                                     static_cast<juce::uint8> (pn.velocity))
                        : juce::MidiMessage::noteOff (pn.midiChannel, pn.note);
                    midiForChain->addEvent (msg, pn.sampleOffset);
                }
            }
        }
        chain->processBlock (chainScratchBuffer, *midiForChain);

        // Sanitize the hosted plugin's output: a buggy third-party VST3 can
        // emit NaN/Inf, which would poison the mix, the meters and the capture.
        // Replace any non-finite sample with silence before it is summed or
        // metered.
        {
            const int sanitiseSamples = juce::jmin (numSamples, chainScratchBuffer.getNumSamples());
            for (int ch = 0; ch < chainScratchBuffer.getNumChannels(); ++ch)
            {
                float* data = chainScratchBuffer.getWritePointer (ch);
                for (int i = 0; i < sanitiseSamples; ++i)
                    if (! std::isfinite (data[i]))
                        data[i] = 0.0f;
            }
        }

        // Per-chain CPU (0047): time this chain's own processBlock with a
        // monotonic clock, express it as a fraction of the block budget
        // (numSamples / sampleRate) and fold it into the smoothed value the
        // 30 Hz snapshot ships. Cheap clock reads only — no locks or
        // allocations — and the read-modify-write is safe because the audio
        // thread is the only writer.
        {
            const auto chainEndTicks = juce::Time::getHighResolutionTicks();
            const double elapsedSeconds = juce::Time::highResolutionTicksToSeconds (
                chainEndTicks - chainStartTicks);
            const double blockSeconds = currentSampleRate > 0.0
                ? static_cast<double> (numSamples) / currentSampleRate : 0.0;
            const float load = ChainCpuMath::blockFraction (elapsedSeconds, blockSeconds);
            chain->cpuFraction.store (
                ChainCpuMath::smooth (chain->cpuFraction.load (std::memory_order_relaxed), load),
                std::memory_order_release);
        }

        // Output volume + hard mute. Muted chains still run (their
        // plugins keep internal state consistent) but contribute nothing
        // to the mix or the capture.
        const float hardGain = chain->isMuted()
            ? 0.0f
            : juce::Decibels::decibelsToGain (chain->getVolumeDb());

        // Monitor contribution: with any chain soloed only the soloed
        // chains are heard (the dry was zeroed above); monitor-mute
        // removes just this chain. Neither touches the capture below,
        // which follows the hard mute + record flags.
        const bool monitorOn = (soloActive ? chain->isMonitorSolo() : true)
                               && ! chain->isMonitorMuted();
        const float monitorGain = monitorOn ? hardGain : 0.0f;

        // Per-chain output meter (post-volume; muted chains read 0).
        // Independent of solo/monitor-mute. Computed PRE-delay (0046), so it
        // keeps reflecting the chain's own output.
        Meter::computeInto (chainScratchBuffer, numSamples,
                            chain->outputLevel, chain->outputPeak, hardGain);

        // Plugin delay compensation: align this chain's output to the global
        // L before it is summed. chainDelays[i] = L - this chain's latency,
        // so the slowest chain waits nothing and the dry path waits L.
        {
            const int chainDelay = chainIndex < static_cast<int> (chainDelays.size())
                ? chainDelays[static_cast<size_t> (chainIndex)] : 0;
            chain->applyOutputDelay (chainScratchBuffer, numSamples, chainDelay);
        }

        const int outOffset = chain->getOutputChannelOffset();
        if (outOffset > 0)
            ChainRouting::sumIntoAtOffset (buffer, chainScratchBuffer, monitorGain,
                                           numSamples, outOffset, 2);
        else
            ChainRouting::sumInto (buffer, chainScratchBuffer, monitorGain, numSamples, numChannels);

        if (chain->isRecordOnCapture() && hardGain > 0.0f)
        {
            ChainRouting::sumInto (recordingMixBuffer, chainScratchBuffer, hardGain, numSamples, numChannels);

            // Stem for this chain shares the capture inclusion rule and the
            // delayed, aligned output, so the stems still sum to the print.
            if (stemPos >= 0)
                stemCapture.writeStem (chainIndex + 1, chainScratchBuffer, stemPos,
                                       hardGain, stemFrames, stemSkip);
        }
    }

    // 2b. Record meter. recordingMixBuffer is the actual print (dry +
    //     recordOnCapture chains), so this reflects what a take or loop
    //     capture would store — independently of the master Output.
    recordMeter.compute (recordingMixBuffer, numSamples, 1.0f);

    // 2c. Jam Mode 4-lane clock-synced audio looper (0074).
    if (jamIsRunning)
    {
        const double curBpm = juce::jmax (20.0, static_cast<double> (bpm.load (std::memory_order_acquire)));
        const int numBeats  = juce::jmax (1, timeSignatureNumerator.load (std::memory_order_acquire));
        const int denom     = juce::jmax (1, timeSignatureDenominator.load (std::memory_order_acquire));
        const double beatSamples = (currentSampleRate * 60.0 / curBpm) * (4.0 / static_cast<double> (denom));
        const int samplesPerBar = juce::jmax (1, static_cast<int> (std::llround (beatSamples * numBeats)));
        jamLooper.processBlock (recordingMixBuffer, buffer, numSamples, jamBlockStartPos, samplesPerBar);
        jamSamplePos.store (jamBlockStartPos + numSamples, std::memory_order_release);
    }

    // 3. Looper capture: tap the record mix so the loop bakes in
    //    whatever the selected chains produce (synth sounds, FX).
    //    Deliberately before the click is mixed in so the click never
    //    ends up in the loop. Uses the same pre-allocated recordBuffer
    //    as the take recorder. In overdub mode the new layer is written
    //    into the region after the existing loop (overdubWritePos) while
    //    audioLoopLength stays fixed, so the loop's wrap boundary never
    //    moves mid-capture; the layer is mixed into the loop on stop.
    // Song section capture (0068): tap the record mix into the shared
    // recordBuffer, skipping the host latency flush at the start. The
    // looper/take captures are mutually exclusive with this one.
    if (songCapture.isCaptureArmed() && recordBuffer != nullptr)
    {
        if (recordLock.tryEnter())
        {
        const auto skip = songCapture.getSourceSkipRemaining();
        if (skip >= numSamples)
        {
            songCapture.consumeSourceSkip (numSamples);
        }
        else
        {
            const int offset = static_cast<int> (juce::jmax (static_cast<int64_t> (0), skip));
            const int frames = numSamples - offset;
            if (frames > 0)
                songCapture.captureBlock (*recordBuffer, maxRecordSamples,
                                          recordingMixBuffer, frames, offset);
            if (skip > 0)
                songCapture.consumeSourceSkip (skip);
        }
            recordLock.exit();
        }
    }

    if (looper.isCaptureArmed() && recordBuffer != nullptr)
    {
        // Fixed-length capture (0022): the target is computed once per block;
        // the module stops the capture and leaves an auto-stop pending when it
        // is reached. trimLooperToMusicalGrid() then stores exactly N bars, so
        // the loop stays on the grid regardless of the stop's block boundary.
        const auto target = juce::jmin (
            LooperGrid::computeFixedLengthSamples (looper.getLengthBars(),
                                                   currentSampleRate,
                                                   bpm.load (std::memory_order_acquire),
                                                   meter),
            static_cast<int64_t> (maxRecordSamples));

        // Serialised with the message thread via recordLock (it reallocates
        // *recordBuffer while starting/finalising a capture); tryEnter so the
        // audio thread never blocks. A busy lock drops this block's write —
        // one block at a capture boundary, never a dropout.
        if (recordLock.tryEnter())
        {
            looper.captureBlock (*recordBuffer, maxRecordSamples,
                                 recordingMixBuffer, loopFrames, target, loopSkip);
            recordLock.exit();

            // The leading L-frame flush has been consumed: the next block starts
            // writing at the module's new position.
            if (loopSkip > 0)
                loopCaptureSkipRemaining.fetch_sub (loopSkip, std::memory_order_acq_rel);
        }
    }

    // 4. Record the clean (post-gain, pre-click) record mix. Access to
    //    the record buffer is serialised with the message thread via
    //    recordLock; tryEnter so the audio thread never blocks on it (the
    //    message thread holds it while finalising a take / starting an
    //    overdub). A busy lock drops this block's write — one block at a
    //    capture boundary, never a dropout, because the message thread only
    //    holds it around start/stop of the capture.
    if (takeRecorder.isRecordingRequested() && recordBuffer != nullptr)
    {
        if (recordLock.tryEnter())
        {
            takeRecorder.write (*recordBuffer, maxRecordSamples, recordingMixBuffer,
                                takeFrames, takeSkip);
            recordLock.exit();

            // Consume the capture cursor offset only for a write that
            // actually happened (a busy lock drops this block).
            if (takeSkip > 0)
                takeCaptureSkipRemaining.fetch_sub (takeSkip, std::memory_order_acq_rel);
        }
    }

    // 5. Compute input levels from the clean post-gain dry snapshot so
    //    neither the click nor chain processing (nor monitor solo, which
    //    clears the dry from the monitor buffer) pumps the meter.
    computeLevels (chainInputBuffer, numSamples);

    // Tuner input window (0034): the clean post-gain signal, mono-summed,
    // filled only while the tuner is open. Single producer (this thread).
    if (tunerOpen.load (std::memory_order_acquire) && ! tunerRing.empty())
    {
        const int tunerChannels = juce::jmax (1, chainInputBuffer.getNumChannels());
        int64_t write = tunerRingWrite.load (std::memory_order_relaxed);
        for (int i = 0; i < numSamples; ++i)
        {
            float s = 0.0f;
            for (int ch = 0; ch < tunerChannels; ++ch)
                s += chainInputBuffer.getSample (ch, i);
            tunerRing[static_cast<size_t> (write % tunerRingSize)] =
                s / static_cast<float> (tunerChannels);
            ++write;
        }
        tunerRingWrite.store (write, std::memory_order_release);

        // Publish a race-free snapshot for TunerWorker whenever the previous
        // snapshot has been consumed (safe at 96-192 kHz).
        if (write >= tunerWindowSize
            && tunerSnapshot.size() == static_cast<size_t> (tunerWindowSize)
            && ! tunerSnapshotReady.load (std::memory_order_acquire))
        {
            for (int i = 0; i < tunerWindowSize; ++i)
            {
                const auto idx = static_cast<size_t> (
                    (write - tunerWindowSize + i) % tunerRingSize);
                tunerSnapshot[static_cast<size_t> (i)] = tunerRing[idx];
            }
            tunerSnapshotReady.store (true, std::memory_order_release);
        }
    }

    // 6. Audio loop playback. Runs after the chains so the already-
    //    processed loop audio isn't re-processed (it was captured
    //    post-chain). Mixed over the live input rather than replacing
    //    it, so you can play over the loop. Reads the cropped window
    //    [audioLoopStart, audioLoopStart + audioLoopLength). The whole
    //    block is filled from the loop — it keeps playing across its
    //    wrap instead of leaving the block's remainder as silent
    //    live-through (a "goes silent" hole at every loop cycle).
    if (recordBuffer != nullptr)
    {
        // Per-sample playback so each cycle can be de-clicked with a short
        // fade in/out at the seam. The module keeps the phase wrapping to 0 so
        // every cycle starts exactly at the loop start, and forces forward 1x
        // while an overdub captures. The DSP lives in LoopPlayback (unit
        // tested). The loop playback meter tracks the post-gain peak added
        // this block; the level decays in timerCallback when playback stops.
        const float loopGain = juce::Decibels::decibelsToGain (
            loopLevel.load (std::memory_order_acquire));
        float loopPeakThisBlock = 0.0f;
        // Same recordLock guard as the capture above: the message thread can
        // reallocate *recordBuffer around start/stop. A busy lock skips this
        // block's playback — one block at a capture boundary, never a dropout.
        bool loopPlayed = false;
        if (recordLock.tryEnter())
        {
            loopPlayed = looper.renderPlayback (buffer, *recordBuffer, numSamples,
                                                loopGain, loopCrossfadeSamples,
                                                loopPeakThisBlock);
            recordLock.exit();
        }
        if (loopPlayed)
            loopPlayMeter.setPeak (loopPeakThisBlock);
    }

    // 6b. Take-recorder overdub playback: while a layered capture is
    //     running, play the pending take additively (looping) so the
    //     player hears it while playing along. Monitor-only — never added
    //     to recordingMixBuffer, so the captured layer holds only the new
    //     playing. Started from position 0 when the capture begins, so the
    //     layer aligns with the take's first sample.
    // Song playback (0068): monitor-only, added after the chains and the
    // loop playback so the captured takes are never re-processed. The
    // click is rendered from the song position; the capture path is
    // untouched, so a take can never contain the backing.
    // Only play a snapshot that belongs to the current run: a restart
    // publishes a new buffer + bounds + start position as one object, and the
    // audio thread may still be holding the previous snapshot for a block.
    const uint64_t runGeneration = songRunGeneration.load (std::memory_order_acquire);
    if (songPlaying.load (std::memory_order_acquire)
        && blockSongPlayback != nullptr
        && blockSongPlayback->generation == runGeneration
        && blockSongPlayback->audio != nullptr)
    {
        const auto& snapshot = *blockSongPlayback;
        const auto* audio = snapshot.audio.get();
        const int64_t total = audio->getNumSamples();
        // First block of a run seeds from the snapshot's start (the message
        // thread's position write cannot be clobbered by the old run); later
        // blocks continue from the published position.
        int64_t pos = blockSongRunGeneration == snapshot.generation
            ? songPlayPos.load (std::memory_order_acquire)
            : snapshot.startSample;
        blockSongRunGeneration = snapshot.generation;
        const int64_t clickPos = pos;
        int written = 0;
        const int copyChannels = juce::jmin (numChannels, audio->getNumChannels());
        const int64_t loopStart = juce::jlimit<int64_t> (0, total, snapshot.loopStart);
        const int64_t loopEnd = juce::jlimit<int64_t> (loopStart, total, snapshot.loopEnd);

        while (written < numSamples)
        {
            const int64_t limit = snapshot.loopSection ? loopEnd : total;
            if (pos >= limit)
            {
                if (snapshot.loopSection)
                    pos = loopStart;
                else
                {
                    songPlaying.store (false, std::memory_order_release);
                    break;
                }
            }

            const int toCopy = static_cast<int> (juce::jmin (
                static_cast<int64_t> (numSamples - written),
                juce::jmin (limit - pos, total - pos)));
            if (toCopy <= 0)
                break;

            for (int ch = 0; ch < copyChannels; ++ch)
                buffer.addFrom (ch, written, *audio, ch,
                                static_cast<int> (pos), toCopy);
            pos += toCopy;
            written += toCopy;
        }

        // A newer run may have started (or a stop may have reset the position)
        // while this block rendered; never stamp the old run's position over
        // it.
        if (songPlaying.load (std::memory_order_acquire)
            && songRunGeneration.load (std::memory_order_acquire) == snapshot.generation)
            songPlayPos.store (pos, std::memory_order_release);

        if (metronomeEnabled.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, clickPos, numSamples,
                                    audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer,
                                    clickOutputChannelOffset.load (std::memory_order_acquire));
    }

    if (takeRecorder.isOverdubCapture())
        takeRecorder.renderOverdubMonitor (buffer, numSamples, loopCrossfadeSamples);

    // 7. Playback overwrites the output buffer. Done after recording so
    //    monitoring of the input stops while a snippet is playing.
    if (playbackActive.load (std::memory_order_acquire))
        renderPlayback (buffer, numSamples);

    // 7b. Take-review playback. Rendered the same way (overwrites the
    //    output) so the user hears exactly the take that was captured.
    //    Mutually exclusive with snippet/looper playback — the entry
    //    points stop each other.
    if (takeRecorder.isReviewPlaying())
        takeRecorder.renderReview (buffer, numSamples);

    // 7c. Melody audition (0054): add the extracted melody on top of the
    //     output. Monitor-only — never part of recordingMixBuffer — and
    //     startRecording stops it so it can never leak into a capture.
    if (melodyPlayer.isPlaying())
        melodyPlayer.render (buffer, numSamples);

    // 8. Looper count-in: play the click, advance the beat clock, and flip
    //    into capture once the configured beats have elapsed. Mirrors the
    //    take-recorder pre-roll below but drives the looper's own capture
    //    state. Rendered post-chain so the click is at the same level and
    //    colour as the take recorder's.
    // Song section count-in (0068): the same one-bar/N-beat pre-roll and
    // continuous click clock as the looper, but it arms SongCapture rather
    // than the looper. The first block after the count-in skips the host
    // latency flush so the take starts on the downbeat.
    if (songCapture.isPreRollActive())
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        const bool done = PreRoll::isComplete (
            newPos, currentSampleRate,
            bpm.load (std::memory_order_acquire),
            songCapture.getCountInBeats(),
            meter.beatUnit);

        if (done)
        {
            songCapture.beginCapture();
            songCapture.setSourceSkip (effectiveLatencySamples.load (std::memory_order_acquire));
            if (clockRunning.load (std::memory_order_acquire))
                midiStartPending.store (true, std::memory_order_release);
        }

        metronomePosition.store (newPos, std::memory_order_release);
        transportPosition.store (newPos, std::memory_order_release);
        clockAdvancedThisBlock = true;
    }

    if (looper.isPreRollActive())
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        const bool done = PreRoll::isComplete (
            newPos, currentSampleRate,
            bpm.load (std::memory_order_acquire),
            looper.getCountInBeats(),
            meter.beatUnit);

        if (done)
        {
            // Overdub captures keep the existing loop length — only a fresh
            // capture resets it. The module starts the loop from the top
            // exactly when the layer capture begins so the layer aligns with
            // the loop downbeat (the count-in played over silence).
            looper.beginCapture();

            // Capture is starting: the print is delayed by the latched L, so
            // skip that leading flush before the first written frame.
            loopCaptureSkipRemaining.store (
                effectiveLatencySamples.load (std::memory_order_acquire),
                std::memory_order_release);

            // Capture is starting: re-sync external gear when the clock
            // is already running (the header-level clock toggle).
            if (clockRunning.load (std::memory_order_acquire))
                midiStartPending.store (true, std::memory_order_release);
        }
        metronomePosition.store (newPos, std::memory_order_release);
        transportPosition.store (newPos, std::memory_order_release);
        clockAdvancedThisBlock = true;
    }

    // 9. Pre-roll (count-in) for the take recorder: add the click to the
    //    output, advance the position, and flip into recording once the
    //    configured number of beats has elapsed. Uses metronomePosition as
    //    the continuous beat clock so counts stay evenly spaced across the
    //    transition into recording — no double-click mid-block.
    if (takeRecorder.isPreRollActive())
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        const bool done = PreRoll::isComplete (
            newPos, currentSampleRate,
            bpm.load (std::memory_order_acquire),
            countInBeats.load (std::memory_order_acquire),
            meter.beatUnit);

        if (done)
        {
            takeRecorder.endCountIn();
            transportPosition.store (0, std::memory_order_release);
            metronomePosition.store (newPos, std::memory_order_release);
            clockAdvancedThisBlock = true;
            beginActualRecording();
        }
        else
        {
            transportPosition.store (newPos, std::memory_order_release);
            metronomePosition.store (newPos, std::memory_order_release);
            clockAdvancedThisBlock = true;
        }
    }

    // 10. Click during recording. The metronome beat clock runs
    //    continuously from the recording start (or count-in end) so
    //    beats land at evenly-spaced positions regardless of when the
    //    recording was started. The clock keeps advancing even when
    //    the metronome is muted, so toggling the metronome back on
    //    doesn't shift the beat grid. clickDuringCapture off = the
    //    click only plays during the count-in, never through the take.
    if (takeRecorder.isRecordingRequested()
        && ! clockAdvancedThisBlock)
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire)
            && clickDuringCapture.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        metronomePosition.store (newPos, std::memory_order_release);
        transportPosition.store (newPos, std::memory_order_release);
        clockAdvancedThisBlock = true;
    }

    // 11. Click during looper capture. Same beat clock, so the looper's
    //    count-in flows straight into capture with evenly spaced beats.
    //    Mixed after the capture tap so the click never lands in the loop.
    //    The same header-level clickDuringCapture gates the click — off
    //    means count-in only, never through the capture itself.
    if (looper.isCaptureArmed()
        && ! clockAdvancedThisBlock)
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire)
            && clickDuringCapture.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        metronomePosition.store (newPos, std::memory_order_release);
        transportPosition.store (newPos, std::memory_order_release);
        clockAdvancedThisBlock = true;
    }

    // Click through the song capture (count-in already advanced the clock).
    if (songCapture.isCaptureArmed() && ! clockAdvancedThisBlock)
    {
        const int64_t startPos = metronomePosition.load (std::memory_order_acquire);
        if (metronomeEnabled.load (std::memory_order_acquire)
            && clickDuringCapture.load (std::memory_order_acquire))
            metronomePlayer.render (buffer, startPos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));

        const int64_t newPos = startPos + numSamples;
        metronomePosition.store (newPos, std::memory_order_release);
        transportPosition.store (newPos, std::memory_order_release);
        clockAdvancedThisBlock = true;
    }

    // 12. MIDI clock output. Clock pulses (0xF8) are generated at
    //    24 ppqn from the continuous metronomePosition so they align
    //    with the audible metronome and run through count-in into the
    //    recording. The header-level clock toggle keeps it alive: with
    //    midiClockOnRecord off the clock advances the position itself
    //    so it runs free — the user can drive a drum machine's presets
    //    without recording, and the audible click plays along so the
    //    beats can be heard (subject to the metronome toggle). With
    //    midiClockOnRecord on, the clock only runs while a take or
    //    loop capture is active (count-in included) and stops when the
    //    capture ends. Takes and loop captures ride the clock either
    //    way, re-syncing with a Start at actual-recording / capture
    //    time. Queued MIDI Start / Stop are flushed here so the
    //    receiver gets them at a block boundary.
    //
    //    Song rehearsal (0066) shares the same free-run path: while
    //    practiceRunning is set the position advances and the click sounds
    //    even with the MIDI clock off. It only gates the audible click
    //    (subject to the master metronome toggle, never clickDuringCapture)
    //    and never drives MIDI output — renderMidiClockInBlock stays gated on
    //    clockRunning alone.
    {
        refreshClockRunning();

        const bool clockEnabled = clockRunning.load (std::memory_order_acquire);
        const bool practiceEnabled = practiceRunning.load (std::memory_order_acquire);
        const bool freeRan = (clockEnabled || practiceEnabled)
            && metronomePosition.load (std::memory_order_acquire) == blockStartMetronomePos;

        if (freeRan)
        {
            metronomePosition.store (blockStartMetronomePos + numSamples,
                                     std::memory_order_release);
            clockAdvancedThisBlock = true;

            // Sound the click for the free-running clock or the song
            // rehearsal so the beats are audible without recording or
            // looping. Rehearsal obeys only the master click toggle, so
            // clickDuringCapture can't silence it. Takes and loop captures
            // ride the same clock and gate their own click with
            // clickDuringCapture.
            if (metronomeEnabled.load (std::memory_order_acquire))
                metronomePlayer.render (buffer, blockStartMetronomePos, numSamples, audioClickBuffer, audioAccentClickBuffer, audioSubClickBuffer, clickOutputChannelOffset.load (std::memory_order_acquire));
        }

        const int64_t clockPos = metronomePosition.load (std::memory_order_acquire);
        renderMidiClockInBlock (midiMessages, clockPos, numSamples);

        // Flush pending start / stop at sample 0 so downstream
        // hardware sees the command before the next clock pulse.
        if (midiStartPending.exchange (false, std::memory_order_acquire))
            midiMessages.addEvent (juce::MidiMessage::midiStart(), 0);
        if (midiStopPending.exchange (false, std::memory_order_acquire))
            midiMessages.addEvent (juce::MidiMessage::midiStop(), 0);
    }

    // 13. Master monitor output. Applied last so it scales everything the
    //     user hears (live mix, loop, take/snippet playback, click)
    //     without touching the recording capture — recordingMixBuffer
    //     was written above — or the loop capture tap. The parameter is
    //     stored in dB.
    {
        const auto outputGain = juce::Decibels::decibelsToGain (
            apvts.getRawParameterValue ("PlaybackVolume")->load());
        for (int channel = 0; channel < numChannels; ++channel)
            buffer.applyGain (channel, 0, numSamples, outputGain);
    }

    // 13b. Tuner monitor mute (session-only, 0034): silence what is heard
    //      while tuning. recordingMixBuffer was written above, so the capture
    //      is untouched; the OUT meter below then reads the muted signal.
    if (tunerOpen.load (std::memory_order_acquire)
        && tunerMonitorMute.load (std::memory_order_acquire))
    {
        for (int channel = 0; channel < numChannels; ++channel)
            buffer.clear (channel, 0, numSamples);
    }

    // 13c. Monitor/output soft-clip guard (0048). After the master Output and
    //      the tuner mute, before the OUT meter, so the meter reads the guarded
    //      signal. Monitor-only: recordingMixBuffer was written above, so the
    //      print and the record meter are untouched. Disabled = bit-identical
    //      no-op. When the guard limits a sample past the ceiling it latches
    //      the OUT clip indicator, so the LED warns to back Output off.
    if (clipGuardEnabled.load (std::memory_order_acquire))
    {
        const float ceiling = SoftClip::ceilingGain (clipGuardCeilingDb.load (std::memory_order_acquire));

        if (SoftClip::processBuffer (buffer, numSamples, ceiling, true))
            outputMeter.latchClip();
    }

    // 14. Output meter: the post-master-Output monitor signal — what the
    //     user actually hears. Computed last so it includes the click and
    //     any snippet/loop playback.
    outputMeter.compute (buffer, numSamples, 1.0f);
}

void BluePrinterAudioProcessor::renderMidiClockInBlock (juce::MidiBuffer& midiMessages,
                                                        int64_t metronomePos,
                                                        int numSamples)
{
    if (! clockRunning.load (std::memory_order_acquire))
        return;

    MidiClock::forEachPulse (metronomePos, numSamples, currentSampleRate,
                             bpm.load (std::memory_order_acquire),
                             [this, &midiMessages] (int offset)
    {
        midiMessages.addEvent (juce::MidiMessage::midiClock(), offset);

        // Also punch out directly for standalone mode so external
        // MIDI hardware receives the clock regardless of host routing.
        midiClockOutput.sendClock();
    });
}

void BluePrinterAudioProcessor::renderPlayback (juce::AudioBuffer<float>& destination, int numSamples)
{
    // Never block or touch the library here: pick up the message thread's
    // published snippet with a try-lock. A busy lock keeps the previous
    // snapshot (its shared_ptr keeps it alive).
    if (playbackLock.tryEnter())
    {
        audioPlaybackSnippet = playbackSnippet;
        playbackLock.exit();
    }

    const int currentId = playingSnippetId.load (std::memory_order_acquire);
    if (currentId < 0)
    {
        playbackActive.store (false, std::memory_order_release);
        return;
    }

    // The message thread publishes the snippet before flipping the id and
    // active flags, so a fresh start may need one block before this
    // snapshot catches up. Wait (silence) rather than reading the library
    // from the audio thread.
    if (audioPlaybackSnippet == nullptr
        || audioPlaybackSnippet->id != currentId
        || audioPlaybackSnippet->audio == nullptr)
        return;

    const auto& audio = *audioPlaybackSnippet->audio;
    auto readPos = static_cast<int> (playbackReadPos.load (std::memory_order_acquire));
    const int totalSamples = audio.getNumSamples();

    // A seek queued by the message thread (click/drag on the waveform, or
    // a start-with-offset) is applied here. Clamp so a seek past the end
    // can't skip the whole snippet.
    const auto pendingSeek = playbackSeekSamples.exchange (-1, std::memory_order_acq_rel);
    if (pendingSeek >= 0)
        readPos = juce::jlimit (0, juce::jmax (0, totalSamples - 1), static_cast<int> (pendingSeek));

    if (readPos >= totalSamples)
    {
        playbackActive.store (false, std::memory_order_release);
        playingSnippetId.store (-1, std::memory_order_release);
        playbackReadPos.store (0, std::memory_order_release);
        return;
    }

    const int channels = juce::jmin (destination.getNumChannels(), audio.getNumChannels());
    const int toCopy   = juce::jmin (numSamples, totalSamples - readPos);

    // Non-destructive per-snippet trim, applied before the master Output.
    const float snippetGain = juce::Decibels::decibelsToGain (
        playbackGainDb.load (std::memory_order_acquire));
    for (int ch = 0; ch < channels; ++ch)
    {
        destination.copyFrom (ch, 0, audio, ch, readPos, toCopy);
        if (snippetGain != 1.0f)
            destination.applyGain (ch, 0, toCopy, snippetGain);
    }

    // Fill the rest of the buffer with silence if playback ends mid-block.
    if (toCopy < numSamples)
    {
        for (int ch = 0; ch < destination.getNumChannels(); ++ch)
            destination.clear (ch, toCopy, numSamples - toCopy);
    }

    readPos += toCopy;
    playbackReadPos.store (readPos, std::memory_order_release);

    if (readPos >= totalSamples)
    {
        playbackActive.store (false, std::memory_order_release);
        playingSnippetId.store (-1, std::memory_order_release);
        playbackReadPos.store (0, std::memory_order_release);
    }
}

void BluePrinterAudioProcessor::computeLevels (const juce::AudioBuffer<float>& source, int numSamples)
{
    inputMeter.compute (source, numSamples, 1.0f);
}

void BluePrinterAudioProcessor::resetClip (const juce::String& target)
{
    const bool all = target == "all";
    if (all || target == "input")  inputMeter.resetClip();
    if (all || target == "record") recordMeter.resetClip();
    if (all || target == "output") outputMeter.resetClip();
    if (all || target == "loop")   loopPlayMeter.resetClip();
}

//==============================================================================
void BluePrinterAudioProcessor::startRecording()
{
    if (takeRecorder.isActive())
        return;
    if (songCapture.isActive())
        return;
    stopSongPlayback();

    if (playbackActive.load (std::memory_order_acquire))
        stopPlayback();

    // A capture started while a melody audition was playing: stop it so the
    // synth can never leak into the take (0054).
    stopMelodyPlayback();
    takeRecorder.stopReview();

    if (recordBuffer == nullptr || maxRecordSamples <= 0)
        return;

    // A capture takes over the transport: the song rehearsal stops (0066).
    clearPracticeRunning();

    // The looper and the take recorder share recordBuffer; don't let
    // them capture simultaneously.
    if (looper.isActive())
        setLooperRecording (false);

    const int beats = countInBeats.load (std::memory_order_acquire);
    metronomePosition.store (0, std::memory_order_release);

    // Overdub: when the Dub toggle is on and there is a pending take to
    // layer onto, this capture records a new layer after the take instead
    // of replacing it. The layer plays back the take while you play along
    // and is wrap-mixed in on stop. Fresh otherwise.
    bool overdubStart = takeRecorder.wantsOverdub();

    // C1: stage the shared record buffer here on the message thread, under
    // the record lock. The audio thread only flips the capture atomics
    // (arm*Staged) when the count-in ends, so processBlock never clears or
    // copies the buffer.
    {
        const juce::ScopedLock sl (recordLock);
        if (overdubStart && ! takeRecorder.stageOverdub (*recordBuffer))
            overdubStart = false;
        if (! overdubStart)
            takeRecorder.stageFresh (*recordBuffer);
    }
    takeRecorder.markOverdubPending (overdubStart);

    // Stems and companion dry (DI) are captured for fresh takes only; an
    // overdub layer is not a fresh mix (0038, 0069).
    if (overdubStart)
    {
        stemCapture.clear();
        disarmDryCapture();
    }
    else
    {
        armStemsForCapture ("take");
        armDryCapture();
    }

    if (metronomeEnabled.load (std::memory_order_acquire) && beats > 0)
    {
        // Count-in: play N beats of click, then start recording. The
        // transition to actual recording happens in processBlock.
        transportPosition.store (0, std::memory_order_release);
        takeRecorder.armCountIn();
    }
    else
    {
        beginActualRecording();
    }

    // The take may drive the MIDI clock: start it now so external gear
    // syncs from the first count-in beat (or from recording start when
    // there is no count-in).
    updateClockRunState();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setLooperRecording (bool enabled)
{
        if (songCapture.isActive())
            return;
        stopSongPlayback();
    if (enabled)
    {
        // The looper and the take recorder share recordBuffer; don't let
        // them capture simultaneously.
        if (takeRecorder.isActive())
            stopRecording();

        if (recordBuffer == nullptr || maxRecordSamples <= 0)
            return;

        // A loop capture takes over the transport: the song rehearsal stops
        // (0066).
        clearPracticeRunning();

        // A loop capture no longer invalidates the take stack (0037): the
        // takes own their audio, so the shared recordBuffer is free to reuse.

        const bool overdubbing = looper.isOverdub()
            && looper.isLooping()
            && looper.getLength() > 0;

        // Whether a count-in will run. During an overdub count-in the loop
        // stays silent and is started from the top only when capture begins,
        // so the new layer lines up with the loop downbeat.
        const bool countIn = metronomeEnabled.load (std::memory_order_acquire)
            && looper.getCountInBeats() > 0;

        if (overdubbing)
        {
            looper.armOverdub (countIn);
            stemCapture.clear();
            disarmDryCapture();
        }
        else
        {
            looper.armFresh();
            // A freshly captured loop is no longer a loaded snippet (0056).
            looperSourceName.clear();
            looperSourceId = -1;
            armStemsForCapture ("loop");
            armDryCapture();
        }

        if (countIn)
        {
            // Count-in: play N beats of click, then start capture. The
            // transition happens in processBlock.
            metronomePosition.store (0, std::memory_order_release);
            transportPosition.store (0, std::memory_order_release);
            looper.armCountIn();
        }
        else
        {
            // Capture is starting without a count-in: skip the leading L
            // frames of the delayed print so the loop starts on the downbeat.
            // Set before the capture arms so no block can write unskipped.
            loopCaptureSkipRemaining.store (
                effectiveLatencySamples.load (std::memory_order_acquire),
                std::memory_order_release);
            looper.armCaptureNow();
            // Capture is starting without a count-in: re-sync external
            // gear if the clock is already running (the header-level
            // clock toggle).
            if (clockRunning.load (std::memory_order_acquire))
                midiStartPending.store (true, std::memory_order_release);
        }
    }
    else
    {
        looper.stopCapture();
        loopCaptureSkipRemaining.store (0, std::memory_order_release);

        // Overdub stop: stop the loop playback first (so the mix below
        // can't race the audio thread's unlocked loop reads), then mix
        // the recorded layer into the loop and refresh the waveform.
        // The loop is left stopped — press Play to hear the result.
        if (looper.consumeOverdubCapture())
        {
            stemCapture.clear();
            looper.stopPlaying();
            // Snapshot the pre-layer loop for undo before mixing (0030).
            if (recordBuffer != nullptr)
            {
                const juce::ScopedLock sl (recordLock);
                looper.pushUndoSnapshot (*recordBuffer);
            }
            const auto layerBase  = looper.getFullLength();
            const auto layerLength = looper.getOverdubWritePos() - layerBase;
            mixOverdubLayer (looper.getStart(), looper.getLength(),
                             layerBase, layerLength, loopPlayMeter);
            refreshLooperPeaks();
        }
        else
        {
            trimLooperToMusicalGrid();
            if (stemCapture.getSource() == "loop")
                finaliseStems (looper.getLength());
        }
    }

    // The looper may drive the MIDI clock: start it when capture begins
    // (with or without count-in — the pre-roll starts the clock so the
    // drum machine is synced by the first capture beat) and stop it when
    // capture ends.
    updateClockRunState();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::refreshLooperPeaks()
{
    const auto full = looper.getFullLength();
    if (recordBuffer == nullptr || full <= 0)
    {
        looper.setPeaks ({});
        return;
    }

    // Peaks cover the FULL loop (crop regions included) so the UI's crop
    // shading can grey the cropped beat ranges over the actual audio.
    std::shared_ptr<juce::AudioBuffer<float>> region;
    {
        const juce::ScopedLock sl (recordLock);
        region = CaptureCopy::copyRegion (*recordBuffer, 0, full);
    }
    if (region != nullptr)
        looper.setPeaks (SnippetLibrary::computePeaks (*region, 256));
    else
        looper.setPeaks ({});
}

void BluePrinterAudioProcessor::trimLooperToMusicalGrid()
{
    const auto captured = looper.getLength();
    if (captured <= 0 || currentSampleRate <= 0.0)
        return;

    // A fresh capture replaces the loop: its layer history no longer applies.

    // Snap to a whole number of bars so the loop's downbeat stays on the
    // beat grid on every cycle. The old code clamped the snapped length
    // back to the raw capture (`jlimit(1, captured, target)`), so a
    // capture that stopped a little short of a bar boundary kept its
    // non-grid length and the loop's downbeat drifted against the click
    // on every wrap — heard as the second cycle starting late. The loop
    // is now exactly the snapped length: audio past the capture is
    // truncated, and a short capture is zero-padded so the grid boundary
    // is preserved. The math lives in LooperGrid::computeLength so it can
    // be unit tested.
    const auto target = LooperGrid::computeLength (captured, currentSampleRate, bpm.load(),
                                                   static_cast<int64_t> (maxRecordSamples),
                                                   currentTimeSignature());
    if (target <= 0)
        return;

    if (recordBuffer != nullptr && target > captured)
    {
        // recordBuffer may still hold a previous take's audio past the
        // capture region, so explicitly silence the padded tail.
        const juce::ScopedLock sl (recordLock);
        LooperGrid::padCaptureTail (*recordBuffer, captured, target);
    }

    // The grid-trimmed capture is the reference every future crop is measured
    // against (Looper::setCrop) so crop changes stay reversible.
    looper.setGridTrimmed (target);
    if (auto dry = extractCapturedDry (target))
        looper.setDryAudio (std::move (dry));
    refreshLooperPeaks();
}

// Mixes a layer region [layerBase, layerBase + layerLength) into the loop
// window [loopStart, loopStart + loopLength), wrapping across loop cycles
// pedal-style — play past the end and it layers on top of the next cycle.
// Shared by the looper (loopStart = audioLoopStart) and the take recorder
// (loopStart = 0, loopLength = takeLength). Message thread only: capture is
// stopped and playback is off, so the only recordBuffer access here is
// ours, under the lock (matching refreshLooperPeaks).
void BluePrinterAudioProcessor::mixOverdubLayer (int64_t loopStart, int64_t loopLength,
                                                 int64_t layerBase, int64_t layerLength,
                                                 Meter& clipMeter)
{
    if (recordBuffer == nullptr || loopLength <= 0 || layerLength <= 0
        || loopStart < 0 || layerBase < 0
        || loopStart + loopLength > recordBuffer->getNumSamples()
        || layerBase + layerLength > recordBuffer->getNumSamples())
        return;

    // Overdub trim: attenuate each new layer before it piles into the
    // loop (0 dB is a no-op).
    const float layerGain = juce::Decibels::decibelsToGain (
        overdubLevel.load (std::memory_order_acquire));

    const juce::ScopedLock sl (recordLock);
    LoopPlayback::mixLayer (*recordBuffer, loopStart, loopLength,
                            layerBase, layerLength, layerGain);

    // The mixed loop can now exceed 0 dBFS even if each layer was
    // trimmed — latch the caller's clip indicator so the UI shows it.
    float peak = 0.0f;
    for (int ch = 0; ch < recordBuffer->getNumChannels(); ++ch)
        peak = juce::jmax (peak, recordBuffer->getMagnitude (
            ch, static_cast<int> (loopStart), static_cast<int> (loopLength)));
    if (peak >= 1.0f)
        clipMeter.latchClip();
}

int BluePrinterAudioProcessor::saveLoopSnippet()
{
    const auto start = looper.getStart();
    const auto captured = looper.getLength();
    if (recordBuffer == nullptr || captured <= 0)
        return -1;

    std::shared_ptr<Snippet> snippet;

    {
        // The audio thread only writes the loop while capture is armed,
        // so a message-thread read here is safe once capture has stopped.
        const juce::ScopedLock sl (recordLock);
        if (looper.isCaptureArmed() || looper.isPreRollActive())
            return -1;

        const auto snippetBuffer = CaptureCopy::copyRegion (*recordBuffer, start, captured);
        if (snippetBuffer == nullptr)
            return -1;

        // A loop loaded from a snippet (0056) saves as a new version of it;
        // a freshly captured loop keeps the timestamped default. The id is a
        // fallback for an unnamed source.
        juce::String defaultName;
        if (looperSourceName.isNotEmpty())
            defaultName = looperSourceName + " overdub";
        else if (looperSourceId >= 0)
            defaultName = "Snippet " + juce::String (looperSourceId) + " overdub";
        else
            defaultName = "Loop " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S");
        snippet = library.addSnippet (snippetBuffer, getSampleRate(), defaultName);
        if (snippet != nullptr)
        {
            if (auto dry = looper.getCroppedDryAudio())
                library.setSnippetDryAudio (snippet->id, std::move (dry));
        }
    }

    if (snippet == nullptr)
        return -1;


    // One-click save to the library folder, like the take recorder. No
    // folder set = the snippet stays in the in-memory library only.
    juce::File folder;
    {
        juce::ScopedLock lock (libraryFolderLock);
        folder = libraryFolder;
    }
    if (folder.isDirectory())
    {
        juce::String outPath, outDryPath, outError;
        if (library.saveSnippetToFolder (*snippet, folder, outPath, outError, &outDryPath))
        {
            library.markSaved (snippet->id, outPath);
            if (outDryPath.isNotEmpty())
                library.markDrySaved (snippet->id, outDryPath);
        }
        else
        {
            juce::ScopedLock lock (libraryFolderLock);
            lastSaveError = outError;
        }
    }

    listeners.call ([](Listener& l) { l.libraryChanged(); });

    return snippet->id;
}

// Loads a library snippet into the looper as the current loop (0056). The
// snippet is resampled to the session rate and channel-mapped onto the shared
// record buffer; the loop descriptor is then published via Looper::setLoaded
// (which clears the layer history). Non-destructive: the snippet and its files
// are untouched, and a later save writes a new "<source> overdub" snippet.
// Message thread only — resampling allocates.
bool BluePrinterAudioProcessor::loadSnippetIntoLooper (int id, juce::String& outError)
{
    outError.clear();

    if (recordBuffer == nullptr || maxRecordSamples <= 0 || currentSampleRate <= 0.0)
    {
        outError = "The audio device is not ready yet.";
        return false;
    }

    // Refuse while a take or loop capture is active (count-in included). The
    // audio thread is writing the record buffer then.
    if (takeRecorder.isActive() || looper.isActive() || looper.isOverdubCapture())
    {
        outError = "Stop the current capture before loading a snippet.";
        return false;
    }

    auto snippet = library.findById (id);
    if (snippet == nullptr || snippet->audio == nullptr || snippet->numSamples <= 0)
    {
        outError = "Snippet not found.";
        return false;
    }

    const double sourceRate = snippet->sampleRate > 0.0 ? snippet->sampleRate : currentSampleRate;
    const double targetRate = currentSampleRate;

    const int64_t resampledSamples = Resampler::resampledLength (snippet->numSamples,
                                                                sourceRate, targetRate);
    if (resampledSamples <= 0)
    {
        outError = "The snippet has no audio to load.";
        return false;
    }

    // Overdub layers are written after the loop, so keep half the record buffer
    // free for them (the whole point of loading a snippet is to play over it).
    const int64_t capacity = static_cast<int64_t> (maxRecordSamples) / 2;
    if (resampledSamples > capacity)
    {
        const auto maxSeconds = static_cast<int> (capacity / targetRate);
        outError = "Snippet is too long to load into the looper (max "
                   + juce::String (maxSeconds) + " s at this rate).";
        return false;
    }

    // Resample + channel-map on the message thread. A null result means the
    // snippet had no usable audio.
    auto resampled = Resampler::resample (*snippet->audio, sourceRate, targetRate);
    if (resampled.getNumSamples() <= 0)
    {
        outError = "The snippet has no audio to load.";
        return false;
    }

    auto mapped = Resampler::mapChannels (resampled, juce::jmax (1, recordBuffer->getNumChannels()));
    if (mapped.getNumSamples() <= 0)
    {
        outError = "The snippet has no audio to load.";
        return false;
    }

    // Everything that can fail has succeeded; now stop every playback path
    // before swapping the loop out (each would otherwise overwrite the monitor
    // while the buffer changes under it).
    setLooperPlaying (false);
    stopPlayback();
    if (takeRecorder.isReviewPlaying())
        takeRecorder.stopReview();
    stopMelodyPlayback();

    const auto loadedLength = static_cast<int64_t> (mapped.getNumSamples());

    {
        const juce::ScopedLock sl (recordLock);
        recordBuffer->clear();

        const int channels = juce::jmin (recordBuffer->getNumChannels(), mapped.getNumChannels());
        const int samples = static_cast<int> (juce::jmin (
            loadedLength, static_cast<int64_t> (recordBuffer->getNumSamples())));
        for (int ch = 0; ch < channels; ++ch)
            recordBuffer->copyFrom (ch, 0, mapped, ch, 0, samples);

        // Publishes the descriptor and clears the layer undo/redo history.
        looper.setLoaded (loadedLength);
    }

    if (stemCapture.getSource() == "loop")
        stemCapture.clear();

    looperSourceName = snippet->name;
    looperSourceId   = snippet->id;

    refreshLooperPeaks();
    updateLoopClipLatch();
    updateClockRunState();
    listeners.call ([](Listener& l) { l.transportChanged(); });
    return true;
}

//==============================================================================
// Per-chain stem capture (0038).
void BluePrinterAudioProcessor::setCaptureStemsEnabled (bool enabled)
{
    captureStemsEnabled.store (enabled, std::memory_order_release);
    if (! enabled)
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::armStemsForCapture (const juce::String& source)
{
    if (! captureStemsEnabled.load (std::memory_order_acquire) || recordBuffer == nullptr)
    {
        stemCapture.clear();
        return;
    }

    std::vector<juce::String> names;
    {
        const juce::ScopedLock sl (chainLock);
        names.reserve (chains.size());
        for (auto& chain : chains)
            names.push_back (chain->getName());
    }

    stemCapture.arm (source, names, recordBuffer->getNumChannels(), maxRecordSamples);
}

void BluePrinterAudioProcessor::finaliseStems (int64_t length)
{
    if (stemCapture.isArmed())
        stemCapture.finalise (length);
}

bool BluePrinterAudioProcessor::exportStems (const juce::String& source,
                                             const juce::File& target,
                                             juce::String& outError)
{
    if (stemCapture.isArmed())
    {
        outError = "Stop the capture before exporting stems.";
        return false;
    }

    if (! stemCapture.hasStems() || stemCapture.getSource() != source)
    {
        outError = "No stems were captured for this take.";
        return false;
    }

    const auto extension = target.getFileExtension().isNotEmpty()
                               ? target.getFileExtension()
                               : juce::String (".wav");
    const auto folder = target.getParentDirectory();
    const auto baseName = target.getFileNameWithoutExtension();
    const auto start = source == "take" ? takeRecorder.getTrimStart() : 0;
    const auto length = source == "take" ? takeRecorder.getTrimEnd() - start : stemCapture.getLength();
    const double sampleRate = getSampleRate() > 0.0 ? getSampleRate() : 44100.0;

    juce::StringArray usedNames;
    juce::StringArray failures;
    int written = 0;

    for (int i = 0; i < stemCapture.getNumStems(); ++i)
    {
        const auto& stem = stemCapture.getStem (i);

        auto safeName = stem.name.replaceCharacters ("<>:\"/\\|?*", "_").trim();
        if (safeName.isEmpty())
            safeName = "Stem";

        juce::String uniqueName = safeName;
        int suffix = 2;
        while (usedNames.contains (uniqueName))
            uniqueName = safeName + "-" + juce::String (suffix++);
        usedNames.add (uniqueName);

        auto region = CaptureCopy::copyRegion (stem.buffer, start, length);
        if (region == nullptr || region->getNumSamples() <= 0)
        {
            failures.add (uniqueName + ": no audio");
            continue;
        }

        Snippet snippetForExport;
        snippetForExport.name         = uniqueName;
        snippetForExport.audio        = region;
        snippetForExport.numSamples   = length;
        snippetForExport.numChannels  = region->getNumChannels();
        snippetForExport.sampleRate   = sampleRate;
        snippetForExport.gainDb       = 0.0f;

        const auto file = folder.getChildFile (baseName + "-" + uniqueName + extension);

        juce::String fileError;
        if (SnippetLibrary::exportSnippetToFile (snippetForExport, file, false, fileError))
            ++written;
        else
            failures.add (uniqueName + ": " + fileError);
    }

    if (failures.isEmpty())
        return written > 0;

    outError = failures.joinIntoString ("; ");
    return written > 0;
}

void BluePrinterAudioProcessor::setLooperPlaying (bool enabled)
{
    // A song section capture owns the transport; nothing else starts over it.
    if (enabled && (songCapture.isActive() || songCapture.getWritePos() > 0))
        return;

    // Loop playback takes over the transport: the song player and rehearsal
    // stop (0066/0068).
    if (enabled)
    {
        stopSongPlayback();
        clearPracticeRunning();
    }

    // Loop playback supersedes take-review playback.
    if (enabled && takeRecorder.isReviewPlaying())
        takeRecorder.stopReview();

    if (enabled)
        stopMelodyPlayback();

    looper.setPlaying (enabled);
    updateClockRunState();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setLooperLooping (bool enabled)
{
    looper.setLooping (enabled);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Overdub mode (session-only, like looperLooping): with a loop captured
// and looping on, record layers the new input over the loop instead of
// replacing it. Takes effect on the next capture.
void BluePrinterAudioProcessor::setLooperOverdub (bool enabled)
{
    looper.setOverdub (enabled);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Reverse loop playback (session-only, 0036). Takes effect immediately on the
// next block; the phase is preserved so playback continues from where it is.
void BluePrinterAudioProcessor::setLoopPlaybackReverse (bool enabled)
{
    looper.setPlaybackReverse (enabled);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Tape-style half-speed loop playback (session-only, 0036).
void BluePrinterAudioProcessor::setLoopPlaybackHalfSpeed (bool enabled)
{
    looper.setPlaybackHalfSpeed (enabled);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setLooperCountInBeats (int beats)
{
    looper.setCountInBeats (beats);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Fixed capture length in bars (0 = Free). Takes effect on the next capture.
void BluePrinterAudioProcessor::setLooperLengthBars (int bars)
{
    looper.setLengthBars (bars);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setLoopCrop (int startBeats, int endBeats)
{
    if (! looper.setCrop (startBeats, endBeats, currentSampleRate,
                          bpm.load(), currentTimeSignature()))
        return;

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Loop layer undo/redo (0030). The snapshot stacks live in Looper; the
// processor owns the buffer copy/apply and the record lock.
bool BluePrinterAudioProcessor::canEditLoopHistory() const
{
    // Playback/capture must be idle, and the take recorder shares
    // recordBuffer so its capture counts too.
    return looper.isIdle() && ! takeRecorder.isActive();
}

void BluePrinterAudioProcessor::updateLoopClipLatch()
{
    const auto full = looper.getFullLength();
    if (recordBuffer == nullptr || full <= 0)
        return;

    float peak = 0.0f;
    {
        const juce::ScopedLock sl (recordLock);
        const int count = static_cast<int> (full);
        for (int ch = 0; ch < recordBuffer->getNumChannels(); ++ch)
            peak = juce::jmax (peak, recordBuffer->getMagnitude (ch, 0, count));
    }

    if (peak >= 1.0f)
        loopPlayMeter.setPeak (peak);   // latches the clip indicator
    else
        loopPlayMeter.resetClip();
}

void BluePrinterAudioProcessor::undoLoopLayer()
{
    if (! looper.isUndoAvailable() || ! canEditLoopHistory() || recordBuffer == nullptr)
        return;

    {
        const juce::ScopedLock sl (recordLock);
        if (! looper.undo (*recordBuffer))
            return;
    }

    refreshLooperPeaks();
    updateLoopClipLatch();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::redoLoopLayer()
{
    if (! looper.isRedoAvailable() || ! canEditLoopHistory() || recordBuffer == nullptr)
        return;

    {
        const juce::ScopedLock sl (recordLock);
        if (! looper.redo (*recordBuffer))
            return;
    }

    refreshLooperPeaks();
    updateLoopClipLatch();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::clearLoop()
{
    looper.clear();
    loopCaptureSkipRemaining.store (0, std::memory_order_release);
    looperSourceName.clear();
    looperSourceId = -1;
    if (stemCapture.getSource() == "loop")
        stemCapture.clear();
    updateClockRunState();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::beginActualRecording()
{
    // A start (or count-in) that intends to overdub switches to the
    // layering path; the selected take and its audio are kept.
    if (takeRecorder.consumeOverdubPending())
    {
        beginActualTakeOverdub();
        return;
    }

    // The print is delayed by the latched L: skip that leading flush so the
    // saved take begins on the armed downbeat (0046). Set BEFORE the capture
    // is armed, so the audio thread can never write a block without it.
    takeCaptureSkipRemaining.store (
        effectiveLatencySamples.load (std::memory_order_acquire),
        std::memory_order_release);

    // The message thread already staged recordBuffer at startRecording; the
    // audio thread only flips atomics here (C1).
    takeRecorder.armFreshStaged();

    transportPosition.store (0, std::memory_order_release);

    // Re-sync external gear when the clock is already running (the
    // header-level clock toggle): fire Start again so the drum machine
    // restarts its pattern on the take's first beat. When the clock is
    // off, nothing to re-sync — the take records without one.
    if (clockRunning.load (std::memory_order_acquire))
    {
        midiStartPending.store (true, std::memory_order_release);
        midiClockOutput.sendStart();
    }
}

void BluePrinterAudioProcessor::beginActualTakeOverdub()
{
    // The layer was staged into recordBuffer by startRecording; capture the
    // new input after it (writePos = selected length) and let the processor
    // wrap-mix the layer back into the same take on stop.
    // Same capture cursor offset as a fresh take: the layer starts on the
    // loop downbeat, not L frames late (0046). Set before the capture arms.
    takeCaptureSkipRemaining.store (
        effectiveLatencySamples.load (std::memory_order_acquire),
        std::memory_order_release);

    // The message thread already staged the selected take into recordBuffer;
    // the audio thread only flips atomics here (C1).
    takeRecorder.armOverdubStaged();

    transportPosition.store (0, std::memory_order_release);

    // Re-sync external gear when the clock is already running, same as a
    // fresh take.
    if (clockRunning.load (std::memory_order_acquire))
    {
        midiStartPending.store (true, std::memory_order_release);
        midiClockOutput.sendStart();
    }
}

void BluePrinterAudioProcessor::stopRecording()
{
    // The capture cursor offset no longer applies once the take stops.
    takeCaptureSkipRemaining.store (0, std::memory_order_release);

    // Cancel count-in if one is running. Nothing was recorded.
    if (takeRecorder.isPreRollActive())
    {
        const bool wasRecording = takeRecorder.getState() != TakeRecorder::State::Idle;
        takeRecorder.cancelCountIn();
        transportPosition.store (0, std::memory_order_release);
        updateClockRunState();
        if (stemCapture.getSource() == "take")
            stemCapture.clear();

        if (wasRecording)
            listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    if (! takeRecorder.isRecordingRequested()
        && ! takeRecorder.isFinalizePending())
    {
        if (takeRecorder.getState() != TakeRecorder::State::Idle)
        {
            takeRecorder.cancelCountIn();
            if (stemCapture.getSource() == "take")
                stemCapture.clear();
            listeners.call ([](Listener& l) { l.transportChanged(); });
        }
        return;
    }

    takeRecorder.finish();
    transportPosition.store (0, std::memory_order_release);

    // The take no longer drives the clock: Stop unless another source
    // (global toggle, looper) keeps it running.
    updateClockRunState();

    // The message thread is finalising as fast as possible so the snippet
    // appears without waiting for the next transport-timer tick.
    finalizeRecordingOnMessageThread();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::startPlayback (int snippetId, int startSample, bool dry)
{
    if (songCapture.isActive())
        return;
    stopSongPlayback();
    if (snippetId < 0)
        return;

    if (takeRecorder.isRecordingRequested())
        stopRecording();

    // Snippet playback supersedes take-review playback.
    if (takeRecorder.isReviewPlaying())
        takeRecorder.stopReview();

    stopMelodyPlayback();

    // Resolve on the message thread; the audio thread must never call
    // findById (it can block on the library lock).
    auto snippet = library.findById (snippetId);
    if (snippet == nullptr || snippet->audio == nullptr)
        return;

    bool useDry = false;
    std::shared_ptr<Snippet> playbackSource = snippet;
    if (dry && snippet->hasDry())
    {
        double dryRate = snippet->sampleRate;
        juce::String dryErr;
        if (auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, dryErr))
        {
            auto drySnippet = std::make_shared<Snippet> (*snippet);
            drySnippet->audio = dryBuf;
            drySnippet->numChannels = dryBuf->getNumChannels();
            drySnippet->numSamples = dryBuf->getNumSamples();
            drySnippet->sampleRate = dryRate;
            playbackSource = std::move (drySnippet);
            useDry = true;
        }
    }

    // Snippet playback takes over the transport: the song rehearsal stops
    // (0066).
    clearPracticeRunning();

    const auto clampedStart = static_cast<int64_t> (juce::jmax (0, startSample));
    playbackGainDb.store (useDry ? 0.0f : snippet->gainDb, std::memory_order_release);

    {
        const juce::ScopedLock sl (playbackLock);
        if (playbackSnippet != nullptr)
        {
            RetiredPlaybackSnippet retired;
            retired.snippet = std::move (playbackSnippet);
            retired.deadlineGeneration = audioBlockGeneration.load (std::memory_order_acquire)
                                       + retireGraceRefills;
            retiredPlaybackSnippets.push_back (std::move (retired));
        }
        playbackSnippet = std::move (playbackSource);
    }

    playbackReadPos.store (clampedStart, std::memory_order_release);
    playbackSeekSamples.store (clampedStart, std::memory_order_release);
    playingSnippetId.store (snippetId, std::memory_order_release);
    playingSnippetDry.store (useDry, std::memory_order_release);
    playbackActive.store (true, std::memory_order_release);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setPlaybackPosition (int sample)
{
    // Message thread only. Ignore when nothing is sounding; the audio thread
    // clamps against the real snippet length when it applies the seek.
    if (! playbackActive.load (std::memory_order_acquire))
        return;

    playbackSeekSamples.store (static_cast<int64_t> (juce::jmax (0, sample)),
                               std::memory_order_release);
}

void BluePrinterAudioProcessor::stopPlayback()
{
    if (! playbackActive.load (std::memory_order_acquire)
        && playingSnippetId.load (std::memory_order_acquire) < 0)
        return;

    playbackActive.store (false, std::memory_order_release);
    playingSnippetDry.store (false, std::memory_order_release);
    playingSnippetId.store (-1, std::memory_order_release);
    playbackReadPos.store (0, std::memory_order_release);
    playbackSeekSamples.store (-1, std::memory_order_release);
    {
        const juce::ScopedLock sl (playbackLock);
        if (playbackSnippet != nullptr)
        {
            RetiredPlaybackSnippet retired;
            retired.snippet = std::move (playbackSnippet);
            retired.deadlineGeneration = audioBlockGeneration.load (std::memory_order_acquire)
                                       + retireGraceRefills;
            retiredPlaybackSnippets.push_back (std::move (retired));
        }
        playbackSnippet.reset();
    }

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setPracticeRunning (bool enabled, int64_t startSample)
{
    if (! enabled)
    {
        // Idempotent: a redundant stop (Esc, the stop-at-end effect, the
        // editor destructor) doesn't push another snapshot.
        if (practiceRunning.exchange (false, std::memory_order_acq_rel))
            listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // A capture owns the transport. The frontend disables its rehearsal
    // buttons too, so this only guards a stale click.
    if (takeRecorder.isActive() || looper.isActive() || looper.isOverdubCapture()
        || songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    // Rehearsal is not synced to any other playback: stop snippet playback,
    // take review, loop playback, the song player and the melody audition
    // first. Each call notifies on its own; the final notify below covers the
    // position/flag.
    stopSongPlayback();
    stopPlayback();
    setTakePlayback (false);
    setLooperPlaying (false);
    stopMelodyPlayback();

    // The position is the metronome beat clock the click and the frontend
    // bar math both read. The caller has already added the one-bar count-in
    // lead-in, so the song starts on the next downbeat.
    metronomePosition.store (juce::jmax ((int64_t) 0, startSample), std::memory_order_release);
    practiceRunning.store (true, std::memory_order_release);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

bool BluePrinterAudioProcessor::deleteSnippet (int id)
{
    // Hold a strong ref to the snippet so its data is still valid when we
    // remove the files from disk after the library forgets about it.
    auto snippet = library.findById (id);

    const bool removed = library.removeSnippet (id);
    if (removed)
    {
        if (playingSnippetId.load() == id)
            stopPlayback();

        if (snippet != nullptr)
            SnippetLibrary::deleteSavedFiles (*snippet);

        // A deleted snippet leaves every setlist (0035) and every song's
        // section link (0065).
        pruneSetlistsAgainstLibrary();
        pruneSongsAgainstLibrary();

        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
    }
    return removed;
}

bool BluePrinterAudioProcessor::updateSnippetMeta (int id, const juce::String& name, const juce::String& comments)
{
    const bool ok = library.updateMeta (id, name, comments);
    if (ok)
    {
        // Persist the change to the sidecar JSON so the edit survives a
        // reload of the library folder.
        const bool persisted = library.persistMetadata (id);
        if (! persisted)
        {
            juce::ScopedLock lock (libraryFolderLock);
            lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
        }
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return persisted;
    }
    return false;
}

bool BluePrinterAudioProcessor::setSnippetColor (int id, const juce::String& color)
{
    const bool ok = library.updateColor (id, color);
    if (ok)
    {
        // Persist the change to the sidecar JSON so the tag survives a
        // reload of the library folder.
        const bool persisted = library.persistMetadata (id);
        if (! persisted)
        {
            juce::ScopedLock lock (libraryFolderLock);
            lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
        }
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return persisted;
    }
    return false;
}

bool BluePrinterAudioProcessor::setSnippetFavourite (int id, bool favourite)
{
    if (! library.updateFavourite (id, favourite))
        return false;

    // Persist immediately: a star toggle is a discrete action, unlike the
    // gain drag, so no debounce is needed.
    const bool persisted = library.persistMetadata (id);
    if (! persisted)
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return persisted;
}

int BluePrinterAudioProcessor::setSnippetsColor (const std::vector<int>& ids, const juce::String& color)
{
    int changed = 0;
    for (int id : ids)
        if (library.updateColor (id, color))
            ++changed;

    if (changed == 0)
        return 0;

    bool persistFailed = false;
    for (int id : ids)
        if (! library.persistMetadata (id))
            persistFailed = true;
    if (persistFailed)
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }

    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return changed;
}

int BluePrinterAudioProcessor::deleteSnippets (const std::vector<int>& ids)
{
    int removed = 0;
    for (int id : ids)
    {
        auto snippet = library.findById (id);
        if (! library.removeSnippet (id))
            continue;

        if (playingSnippetId.load() == id)
            stopPlayback();
        if (snippet != nullptr)
            SnippetLibrary::deleteSavedFiles (*snippet);
        ++removed;
    }

    if (removed == 0)
        return 0;

    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();
    listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
    return removed;
}

int BluePrinterAudioProcessor::addSnippetsToSetlist (const juce::String& setlistId, const std::vector<int>& ids)
{
    if (setlists.find (setlistId) == nullptr)
        return 0;

    for (int id : ids)
        if (library.findById (id) != nullptr)
            setlists.addSnippet (setlistId, id);

    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return static_cast<int> (ids.size());
}

bool BluePrinterAudioProcessor::setSnippetGain (int id, float gainDb)
{
    if (! library.updateGain (id, gainDb))
        return false;

    // The audio thread renders the trim from an atomic, never from the
    // library's Snippet (which the message thread may be mutating). The
    // library clamps to -24..+24; mirror that here.
    if (playingSnippetId.load (std::memory_order_acquire) == id)
        playbackGainDb.store (juce::jlimit (-24.0f, 24.0f, gainDb),
                             std::memory_order_release);

    // Defer the sidecar write and the library snapshot: the Gain knob
    // emits on every pointer move, and rebuilding the whole snippets
    // payload per tick is what makes such knobs laggy. The in-memory
    // value is correct immediately.
    snippetGainPersistPending = true;
    snippetGainPersistId = id;
    snippetGainPersistDeadline = juce::Time::currentTimeMillis() + 500;
    return true;
}

void BluePrinterAudioProcessor::flushSnippetGainPersist()
{
    if (! snippetGainPersistPending)
        return;

    snippetGainPersistPending = false;
    if (! library.persistMetadata (snippetGainPersistId))
    {
        juce::ScopedLock lock (libraryFolderLock);
        lastSaveError = "Could not save metadata to disk. Make sure a library folder is set.";
    }
    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

bool BluePrinterAudioProcessor::normalizeSnippet (int id)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr || snippet->audio == nullptr)
        return false;

    const auto& audio = *snippet->audio;
    float peak = 0.0f;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        peak = juce::jmax (peak, audio.getMagnitude (ch, 0, audio.getNumSamples()));

    if (peak <= 0.0f)
        return false;

    // Bring the peak to -1 dBFS: gainDb = targetDb - peakDb.
    const float gainDb = SnippetMath::normalizeGainDb (peak);
    if (! setSnippetGain (id, gainDb))
        return false;

    // Normalize is a one-shot user action: persist + refresh now rather
    // than waiting for the debounce.
    flushSnippetGainPersist();
    return true;
}

bool BluePrinterAudioProcessor::exportSnippetToFile (int id, const juce::File& file, bool applyGain,
                                                     juce::String& outError)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr)
    {
        outError = "Snippet no longer exists.";
        return false;
    }

    return library.exportSnippetToFile (*snippet, file, applyGain, outError);
}

bool BluePrinterAudioProcessor::exportSnippetDryToFile (int id, const juce::File& file, juce::String& outError)
{
    auto snippet = library.findById (id);
    if (snippet == nullptr)
    {
        outError = "Snippet no longer exists.";
        return false;
    }

    double dryRate = snippet->sampleRate;
    auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, outError);
    if (dryBuf == nullptr)
        return false;

    if (file.hasFileExtension (".wav") || file.getFileExtension().isEmpty())
        return SnippetLibrary::write24BitWav (*dryBuf, dryRate, file, outError);

    Snippet drySnippet;
    drySnippet.name = snippet->name + " (DI)";
    drySnippet.audio = dryBuf;
    drySnippet.numChannels = dryBuf->getNumChannels();
    drySnippet.numSamples = dryBuf->getNumSamples();
    drySnippet.sampleRate = dryRate;
    drySnippet.gainDb = 0.0f;
    return SnippetLibrary::exportSnippetToFile (drySnippet, file, false, outError);
}

bool BluePrinterAudioProcessor::exportSongTakeDryToFile (const juce::String& songId,
                                                         const juce::String& sectionId,
                                                         const juce::String& takeId,
                                                         const juce::File& file,
                                                         juce::String& outError)
{
    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        outError = "Song not found.";
        return false;
    }
    const SongTake* foundTake = nullptr;
    for (const auto& sec : song->sections)
    {
        if (sec.id != sectionId)
            continue;
        for (const auto& t : sec.takes)
        {
            if (t.id == takeId)
            {
                foundTake = &t;
                break;
            }
        }
    }
    if (foundTake == nullptr || foundTake->dryFile.isEmpty())
    {
        outError = "No dry (DI) file was saved for this take.";
        return false;
    }
    const auto src = songAudio.resolveTakeFile (songId, foundTake->dryFile);
    if (src == juce::File() || ! src.existsAsFile())
    {
        outError = "The dry (DI) file is missing from disk.";
        return false;
    }
    if (file.hasFileExtension (".wav") || file.getFileExtension().isEmpty())
    {
        if (! src.copyFileTo (file))
        {
            outError = "Could not copy dry WAV to " + file.getFullPathName();
            return false;
        }
        return true;
    }

    // Re-encode to AIFF/FLAC if user chose a different lossless format.
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (src));
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->numChannels == 0)
    {
        outError = "Could not decode dry file.";
        return false;
    }
    auto buf = std::make_shared<juce::AudioBuffer<float>> (
        static_cast<int> (reader->numChannels),
        static_cast<int> (reader->lengthInSamples));
    if (! reader->read (buf.get(), 0, buf->getNumSamples(), 0, true, true))
    {
        outError = "Could not read dry audio.";
        return false;
    }
    Snippet s;
    s.audio = buf;
    s.numChannels = buf->getNumChannels();
    s.numSamples = buf->getNumSamples();
    s.sampleRate = reader->sampleRate > 0.0 ? reader->sampleRate : foundTake->sampleRate;
    return SnippetLibrary::exportSnippetToFile (s, file, false, outError);
}

juce::StringArray BluePrinterAudioProcessor::getSupportedExportExtensions() const
{
    return SnippetLibrary::supportedExportExtensions();
}

int BluePrinterAudioProcessor::importAudioFile (const juce::File& file, juce::String& outError)
{
    const int id = library.importAudioFile (file, outError);
    if (id >= 0)
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    return id;
}

int BluePrinterAudioProcessor::importAudioFromBase64 (const juce::String& name,
                                                      const juce::String& base64,
                                                      juce::String& outError)
{
    juce::MemoryOutputStream decoded;
    if (! juce::Base64::convertFromBase64 (decoded, base64) || decoded.getDataSize() == 0)
    {
        outError = "Dropped file could not be read: " + name;
        return -1;
    }

    // The WebView cannot expose a dropped file's path, so name + byte
    // size is the stable identity for duplicate detection.
    const auto sourceKey = "drop:" + name + ":" + juce::String (decoded.getDataSize());

    auto stream = std::make_unique<juce::MemoryInputStream> (decoded.getMemoryBlock());
    const int id = library.importAudioFromStream (std::move (stream), name, sourceKey, outError);
    if (id >= 0)
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    return id;
}

void BluePrinterAudioProcessor::detectSnippetKeyAndNotes (int id)
{
    // Hold a strong ref to the snippet's audio so the worker thread
    // can run KeyDetector on it without racing against a later
    // deleteSnippet. The actual snippet mutation happens back on the
    // message thread inside the callAsync below.
    std::shared_ptr<const juce::AudioBuffer<float>> audio;
    double sampleRate = 0.0;
    {
        auto snippet = library.findById (id);
        if (snippet == nullptr || snippet->audio == nullptr)
            return;
        audio = snippet->audio;
        sampleRate = snippet->sampleRate;
        if (snippet->hasDry())
        {
            double dryRate = sampleRate;
            juce::String dryErr;
            if (auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, dryErr))
            {
                audio = std::move (dryBuf);
                sampleRate = dryRate;
            }
        }
    }

    // Clear the existing key/notes immediately so the UI flips into the
    // "detecting" state without waiting for the worker. If the worker
    // later reports nothing useful, the snippet stays empty.
    if (auto snippet = library.findById (id))
    {
        snippet->key.clear();
        snippet->keyConfidence = 0.0f;
        snippet->detectedNotes.clear();
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    }

    // The detection walks the entire audio buffer and does a 4096-point
    // FFT per frame, so it can take a few hundred ms on a long
    // snippet. Run it on a worker thread and post the result back.
    const auto alive = aliveToken;
    std::thread ([this, id, audio, sampleRate, alive]()
    {
        const KeyDetectionResult result = KeyDetector::detectKey (*audio, sampleRate);
        juce::MessageManager::callAsync ([this, id, result, alive]()
        {
            if (! alive->load (std::memory_order_acquire))
                return;
            auto snippet = library.findById (id);
            if (snippet == nullptr)
                return; // snippet was deleted while we were analysing
            snippet->key            = result.key;
            snippet->keyConfidence  = result.confidence;
            snippet->detectedNotes  = result.detectedNotes;
            if (! library.persistMetadata (id))
            {
                juce::ScopedLock lock (libraryFolderLock);
                lastSaveError = "Key detection result could not be saved to disk. Make sure a library folder is set and the file is writable.";
            }
            listeners.call ([](Listener& l) { l.libraryChanged(); });
        });
    }).detach();
}

juce::String BluePrinterAudioProcessor::getLibraryFolder() const
{
    juce::ScopedLock lock (libraryFolderLock);
    return libraryFolder.getFullPathName();
}

void BluePrinterAudioProcessor::setLibraryFolder (const juce::File& folder)
{
    {
        juce::ScopedLock lock (libraryFolderLock);
        libraryFolder = folder;
    }

    // Persist the new folder so the standalone remembers it on next
    // launch. Done before loadFromFolder so a crash mid-load still
    // leaves the folder choice saved. Must be called outside the lock
    // because persistLibraryFolder re-acquires it (CriticalSection is
    // non-reentrant).
    persistLibraryFolder();

    // Pull any pre-existing recordings from the folder so the user can
    // listen to, edit, or delete them. Skips files that are already loaded.
    if (folder.isDirectory())
    {
        juce::String loadError;
        library.loadFromFolder (folder, loadError);
    }

    // Snippets whose files vanished leave every setlist (0035) and every
    // song's section link (0065).
    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::refreshLibraryFromFolder()
{
    juce::File folder;
    {
        juce::ScopedLock lock (libraryFolderLock);
        folder = libraryFolder;
    }

    if (folder.isDirectory())
    {
        juce::String loadError;
        library.loadFromFolder (folder, loadError);
    }

    // Snippets whose files vanished leave every setlist (0035) and every
    // song's section link (0065).
    pruneSetlistsAgainstLibrary();
    pruneSongsAgainstLibrary();

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::setMetronomeEnabled (bool enabled)
{
    if (metronomeEnabled.load (std::memory_order_acquire) == enabled)
        return;
    metronomeEnabled.store (enabled, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setBpm (float newBpm)
{
    // A song section capture is a fixed-length take: its target, count-in and
    // recorded tempo are latched at arm time. A mid-capture tempo change would
    // mislabel the take, so block it (the UI locks the BPM knob too).
    if (songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    const float clamped = juce::jlimit (20.0f, 300.0f, newBpm);
    if (juce::approximatelyEqual (bpm.load (std::memory_order_acquire), clamped))
        return;
    bpm.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::registerTapTempo (int64_t nowMs)
{
    // Ignore taps while a capture is armed/recording (count-ins included): a
    // mid-capture BPM change would move the looper's fixed-length target and
    // grid trim. The Tap control is disabled in the UI at the same time; this
    // is the authoritative guard.
    if (takeRecorder.isActive() || looper.isActive()
        || songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    if (const auto averaged = tapTempo.tap (nowMs))
        setBpm (static_cast<float> (*averaged));
}

// Notated meter. Only standard denominators are accepted; anything else falls
// back to 4. Changing it never re-times existing loop audio — the grid trim,
// fixed-length target, crop beats and click accents use it going forward.
void BluePrinterAudioProcessor::setTimeSignature (int numerator, int denominator)
{
    // Locked while a song take is armed/recording, like the tempo: the bar
    // length is latched at arm time and the take records the song's meter.
    if (songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    // Only the supported meters are accepted (mirrors the UI selector); any
    // other pair falls back to 4/4.
    static const std::pair<int, int> supported[] = {
        { 2, 4 }, { 3, 4 }, { 4, 4 }, { 5, 4 }, { 6, 8 }, { 7, 8 }, { 9, 8 }, { 12, 8 }
    };
    int n = 4, d = 4;
    for (const auto& m : supported)
    {
        if (m.first == numerator && m.second == denominator)
        {
            n = numerator;
            d = denominator;
            break;
        }
    }

    if (timeSignatureNumerator.load (std::memory_order_acquire) == n
        && timeSignatureDenominator.load (std::memory_order_acquire) == d)
        return;
    timeSignatureNumerator.store (n, std::memory_order_release);
    timeSignatureDenominator.store (d, std::memory_order_release);

    // The accent pattern is per beat of the bar (0050): keep the bits that
    // fit the new numerator and pad new beats as unaccented.
    clickAccentMask.store (MetronomePlayer::fitAccentMaskToBeats (clickAccentMask.load (std::memory_order_acquire), n),
                           std::memory_order_release);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

//==============================================================================
// Built-in tuner (0034): see the TunerWorker definition near the top of this
// file.
void BluePrinterAudioProcessor::setTunerOpen (bool open)
{
    if (tunerOpen.load (std::memory_order_acquire) == open)
        return;

    // Reset the ring pointer BEFORE publishing tunerOpen so processBlock
    // (which gates on tunerOpen) can never observe the flag with a stale
    // write index from the previous session.
    tunerRingWrite.store (0, std::memory_order_release);
    tunerSnapshotReady.store (false, std::memory_order_release);
    tunerOpen.store (open, std::memory_order_release);
    tunerFrequency.store (0.0f, std::memory_order_release);
    tunerConfidence.store (0.0f, std::memory_order_release);

    if (open)
        startTunerWorker();
    else
        stopTunerWorker();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::startTunerWorker()
{
    if (tunerWorker == nullptr)
        tunerWorker = std::make_unique<TunerWorker> (*this);
    tunerWorker->startThread();
}

void BluePrinterAudioProcessor::stopTunerWorker()
{
    if (tunerWorker != nullptr)
    {
        tunerWorker->signalThreadShouldExit();
        tunerWorker->notify();
        tunerWorker->stopThread (500);
        tunerWorker.reset();
    }
}

void BluePrinterAudioProcessor::setTunerMonitorMute (bool muted)
{
    tunerMonitorMute.store (muted, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setTunerReferencePitch (float hz)
{
    tunerReferencePitch.store (juce::jlimit (400.0f, 480.0f, hz), std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setCountInBeats (int beats)
{
    const int clamped = juce::jlimit (0, 16, beats);
    if (countInBeats.load (std::memory_order_acquire) == clamped)
        return;
    countInBeats.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setLoopLevel (float levelDb)
{
    const float clamped = juce::jlimit (-60.0f, 12.0f, levelDb);
    if (loopLevel.load (std::memory_order_acquire) == clamped)
        return;
    loopLevel.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setDryLevel (float levelDb)
{
    const float clamped = juce::jlimit (-60.0f, 0.0f, levelDb);
    if (dryLevel.load (std::memory_order_acquire) == clamped)
        return;
    dryLevel.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setSaveDryEnabled (bool enabled)
{
    if (saveDryEnabled.load (std::memory_order_acquire) == enabled)
        return;
    saveDryEnabled.store (enabled, std::memory_order_release);
    if (auto* props = getUserState())
    {
        props->setValue ("saveDryEnabled", enabled);
        props->saveIfNeeded();
    }
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setTakeReviewDry (bool enabled)
{
    if (takeRecorder.isReviewDry() == enabled)
        return;
    takeRecorder.setReviewDry (enabled);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::armDryCapture()
{
    if (! saveDryEnabled.load (std::memory_order_acquire) || dryRecordBuffer == nullptr)
    {
        disarmDryCapture();
        return;
    }
    {
        const juce::ScopedLock sl (recordLock);
        dryRecordBuffer->clear();
    }
    dryWritePos.store (0, std::memory_order_release);
    dryCaptureArmed.store (true, std::memory_order_release);
}

void BluePrinterAudioProcessor::disarmDryCapture()
{
    dryCaptureArmed.store (false, std::memory_order_release);
    dryWritePos.store (0, std::memory_order_release);
}

std::shared_ptr<juce::AudioBuffer<float>> BluePrinterAudioProcessor::extractCapturedDry (int64_t targetLength)
{
    const bool wasArmed = dryCaptureArmed.exchange (false, std::memory_order_acq_rel);
    const auto written = dryWritePos.exchange (0, std::memory_order_acq_rel);
    if (! wasArmed || dryRecordBuffer == nullptr || written <= 0 || targetLength <= 0)
        return nullptr;

    const int64_t copyLen = juce::jmin (written, targetLength);
    std::shared_ptr<juce::AudioBuffer<float>> dry;
    float peak = 0.0f;
    {
        const juce::ScopedLock sl (recordLock);
        const int chCount = dryRecordBuffer->getNumChannels();
        const int clampedCopy = static_cast<int> (juce::jmin<int64_t> (copyLen, dryRecordBuffer->getNumSamples()));
        if (clampedCopy <= 0 || chCount <= 0)
            return nullptr;
        for (int ch = 0; ch < chCount; ++ch)
            peak = juce::jmax (peak, dryRecordBuffer->getMagnitude (ch, 0, clampedCopy));
        if (peak < 1e-5f)
            return nullptr;

        dry = std::make_shared<juce::AudioBuffer<float>> (chCount, static_cast<int> (targetLength));
        dry->clear();
        for (int ch = 0; ch < chCount; ++ch)
            dry->copyFrom (ch, 0, *dryRecordBuffer, ch, 0, clampedCopy);
    }
    return dry;
}

void BluePrinterAudioProcessor::setOverdubLevel (float levelDb)
{
    const float clamped = juce::jlimit (-60.0f, 0.0f, levelDb);
    if (overdubLevel.load (std::memory_order_acquire) == clamped)
        return;
    overdubLevel.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClipGuardEnabled (bool enabled)
{
    if (clipGuardEnabled.load (std::memory_order_acquire) == enabled)
        return;
    clipGuardEnabled.store (enabled, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClipGuardCeilingDb (float ceilingDb)
{
    if (! std::isfinite (ceilingDb))
        return;

    const float clamped = juce::jlimit (-12.0f, 0.0f, ceilingDb);
    if (clipGuardCeilingDb.load (std::memory_order_acquire) == clamped)
        return;
    clipGuardCeilingDb.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClickLevel (float levelDb)
{
    if (! std::isfinite (levelDb))
        return;
    const float clamped = juce::jlimit (-60.0f, 10.0f, levelDb);
    if (clickLevel.load (std::memory_order_acquire) == clamped)
        return;
    clickLevel.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClickOutputChannelOffset (int offset)
{
    const int clamped = juce::jlimit (0, 30, offset);
    if (clickOutputChannelOffset.load (std::memory_order_acquire) == clamped)
        return;
    clickOutputChannelOffset.store (clamped, std::memory_order_release);
    if (auto* props = getUserState())
    {
        props->setValue ("clickOutputOffset", clamped);
        props->saveIfNeeded();
    }
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClickParams (float pitch, float accentPitch,
                                                float decay, float volume,
                                                float accentVolume, float noise)
{
    clickPitch        = juce::jlimit (400.0f, 3000.0f, pitch);
    clickAccentPitch  = juce::jlimit (400.0f, 3000.0f, accentPitch);
    clickDecay        = juce::jlimit (20.0f, 300.0f, decay);
    clickVolume       = juce::jlimit (0.0f, 1.0f, volume);
    clickAccentVolume = juce::jlimit (0.0f, 1.0f, accentVolume);
    clickNoise        = juce::jlimit (0.0f, 0.3f, noise);

    resynthesizeClicks();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClickSubdivision (int subdivision)
{
    const int value = MetronomePlayer::normaliseSubdivision (subdivision);
    if (clickSubdivision.load (std::memory_order_acquire) == value)
        return;
    clickSubdivision.store (value, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setClickAccentMask (uint16_t mask)
{
    // Clamp to the current bar length so a stale/oversized payload can't leave
    // bits for beats the meter doesn't have.
    const int beats = juce::jmax (1, timeSignatureNumerator.load (std::memory_order_acquire));
    const uint16_t clamped = MetronomePlayer::fitAccentMaskToBeats (mask, beats);

    if (clickAccentMask.load (std::memory_order_acquire) == clamped)
        return;
    clickAccentMask.store (clamped, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::resynthesizeClicks()
{
    const double sampleRate = currentSampleRate;
    if (sampleRate <= 0.0)
        return;

    // Click synthesis lives in ClickSynth (pure, unit-tested). The accent
    // decays a little slower and rings a touch longer than the tick; both
    // get the same onset noise. The subdivision click is derived from the
    // tick voice (half the amplitude) so it sits under the beat.
    const ClickSynth::Voice tickVoice { clickPitch, clickDecay, 0.040, clickVolume, clickNoise };

    // Build the new waveforms OFF the lock so the audio thread is never blocked
    // while the (message-thread) synthesis runs.
    auto newTick = std::make_shared<const std::vector<float>> (
        ClickSynth::render (sampleRate, tickVoice));
    auto newAccent = std::make_shared<const std::vector<float>> (
        ClickSynth::render (sampleRate,
                            { clickAccentPitch, clickDecay * 0.78, 0.055,
                              clickAccentVolume, clickNoise }));
    auto newSub = std::make_shared<const std::vector<float>> (
        ClickSynth::render (sampleRate, ClickSynth::subdivisionVoice (tickVoice)));

    std::shared_ptr<const std::vector<float>> oldTick, oldAccent, oldSub;
    {
        const juce::ScopedLock sl (clickBufferLock);
        oldTick   = std::move (clickBuffer);
        oldAccent = std::move (accentClickBuffer);
        oldSub    = std::move (subClickBuffer);
        clickBuffer       = std::move (newTick);
        accentClickBuffer = std::move (newAccent);
        subClickBuffer    = std::move (newSub);
    }

    // Retire the replaced buffers on the message thread until the audio
    // thread has refilled its snapshot (audioBlockGeneration + 2), so a
    // concurrent audio render can never free the buffer out from under itself.
    if (oldTick != nullptr || oldAccent != nullptr || oldSub != nullptr)
    {
        RetiredClickBuffers retired;
        retired.tick   = std::move (oldTick);
        retired.accent = std::move (oldAccent);
        retired.sub    = std::move (oldSub);
        retired.deadlineGeneration =
            audioBlockGeneration.load (std::memory_order_acquire) + retireGraceRefills;
        retiredClickBuffers.push_back (std::move (retired));
    }
}

void BluePrinterAudioProcessor::collectRetiredClickBuffers (bool force)
{
    if (retiredClickBuffers.empty())
        return;

    const auto generation = audioBlockGeneration.load (std::memory_order_acquire);
    retiredClickBuffers.erase (
        std::remove_if (retiredClickBuffers.begin(), retiredClickBuffers.end(),
            [generation, force] (const RetiredClickBuffers& retired)
            {
                return force || generation >= retired.deadlineGeneration;
            }),
        retiredClickBuffers.end());
}

void BluePrinterAudioProcessor::collectRetiredPlaybackSnippets()
{
    if (retiredPlaybackSnippets.empty())
        return;

    const auto generation = audioBlockGeneration.load (std::memory_order_acquire);
    retiredPlaybackSnippets.erase (
        std::remove_if (retiredPlaybackSnippets.begin(), retiredPlaybackSnippets.end(),
            [generation] (const RetiredPlaybackSnippet& retired)
            {
                return generation >= retired.deadlineGeneration;
            }),
        retiredPlaybackSnippets.end());
}

// -------------------------------------------------------------------------
// MIDI clock output — syncs external drum machines / sequencers
// -------------------------------------------------------------------------

void BluePrinterAudioProcessor::setMidiClockEnabled (bool enabled)
{
    const bool prev = midiClockEnabled.exchange (enabled, std::memory_order_release);
    if (enabled == prev)
        return;

    // The header-level toggle is the master clock source: on = the clock
    // runs (free-running, or recording-only when midiClockOnRecord is
    // on), off = stopped.
    updateClockRunState();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// "Clock: on record" — restrict the clock to take / loop captures
// instead of free-running. Changing the mode re-arbitrates the run
// condition immediately: turning it on while idle stops the clock;
// turning it off while idle starts the free-run.
void BluePrinterAudioProcessor::setMidiClockOnRecord (bool enabled)
{
    const bool prev = midiClockOnRecord.exchange (enabled, std::memory_order_release);
    if (enabled == prev)
        return;

    updateClockRunState();

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

// Atomics-only (safe on both the audio and the message thread). The
// clock runs when the master toggle is on, and either the mode is
// free-run or a take / loop capture is in progress (including its
// count-in pre-roll, so external gear is synced from the first click).
bool BluePrinterAudioProcessor::wantsClockRun() const
{
    if (! midiClockEnabled.load (std::memory_order_acquire))
        return false;

    if (! midiClockOnRecord.load (std::memory_order_acquire))
        return true;

    return takeRecorder.isActive() || looper.isActive();
}

// The clock runs while wantsClockRun() is true. Edges send Start / Stop
// directly to the hardware and queue them for the host buffer. (Takes
// and loop captures ride the clock and re-sync with a Start at
// actual-recording/capture time — see beginActualRecording.)
void BluePrinterAudioProcessor::updateClockRunState()
{
    const bool wantRun = wantsClockRun();

    const bool wasRunning = clockRunning.exchange (wantRun, std::memory_order_acq_rel);

    if (wantRun && ! wasRunning)
    {
        // Rising edge: make sure the output device is open (message
        // thread only) and fire Start so external gear syncs.
        midiClockOutput.open();
        midiStartPending.store (true, std::memory_order_release);
        midiClockOutput.sendStart();
    }
    else if (! wantRun && wasRunning)
    {
        midiStopPending.store (true, std::memory_order_release);
        midiClockOutput.sendStop();
        midiClockOutput.close();
    }
}

void BluePrinterAudioProcessor::refreshClockRunning()
{
    // Message-thread toggle changes already land in clockRunning via
    // updateClockRunState; this mirrors the flag per block so a direct
    // store from a state restore is picked up without waiting for the
    // next user mutation, and commands Start/Stop on the edge (the
    // device open/close itself stays on the message thread).
    const bool wantRun = wantsClockRun();
    const bool wasRunning = clockRunning.exchange (wantRun, std::memory_order_acq_rel);
    if (wantRun == wasRunning)
        return;

    if (wantRun)
    {
        midiStartPending.store (true, std::memory_order_release);
        midiClockOutput.sendStart();
    }
    else
    {
        midiStopPending.store (true, std::memory_order_release);
        midiClockOutput.sendStop();
    }
}

void BluePrinterAudioProcessor::setClickDuringCapture (bool enabled)
{
    clickDuringCapture.store (enabled, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

juce::String BluePrinterAudioProcessor::getMidiOutputDeviceName() const
{
    return midiClockOutput.getDeviceName();
}

void BluePrinterAudioProcessor::setMidiOutputDeviceName (const juce::String& name)
{
    midiClockOutput.setDeviceName (name, clockRunning.load (std::memory_order_acquire));
}

juce::StringArray BluePrinterAudioProcessor::getAvailableMidiOutputDevices() const
{
    return MidiClockOutput::getAvailableDeviceNames();
}

juce::String BluePrinterAudioProcessor::getLastSaveError() const
{
    juce::ScopedLock lock (libraryFolderLock);
    return lastSaveError;
}

void BluePrinterAudioProcessor::clearLastSaveError()
{
    juce::ScopedLock lock (libraryFolderLock);
    lastSaveError.clear();
}

juce::String BluePrinterAudioProcessor::consumeSongNotice()
{
    // Message thread only (finaliseSongCapture and the editor timer both run
    // there), so no lock is needed.
    auto notice = pendingSongNotice;
    pendingSongNotice.clear();
    return notice;
}

std::map<juce::String, juce::String> BluePrinterAudioProcessor::getTagNames() const
{
    return tagNames;
}

void BluePrinterAudioProcessor::setTagName (const juce::String& colorKey, const juce::String& name)
{
    // Message thread only — this map feeds the UI snapshot directly.
    const auto trimmed = name.trim();
    if (trimmed.isEmpty())
        tagNames.erase (colorKey);
    else
        tagNames[colorKey] = trimmed;

    // Debounce the disk write to the 30 Hz timerCallback (see
    // flushTagNamePersist): a synchronous write of the whole properties
    // file inside the WebView2 event dispatch blocks the browser's
    // message pump and can trip reentrancy crashes. The in-memory state
    // is already correct, so the UI snapshot stays fresh.
    tagPersistPending = true;
    tagPersistDeadline = juce::Time::currentTimeMillis() + 500;

    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::flushTagNamePersist()
{
    if (! tagPersistPending)
        return;

    tagPersistPending = false;
    if (auto* props = getUserState())
    {
        // Serialize as a flat JSON object {"red": "name", ...} without
        // any var/DynamicObject wrapping — plain string building, so
        // nothing reference-counted can dangle. `JSON::escapeString`
        // only escapes the characters; the double quotes around each
        // key/value are ours, because JSONParser requires quoted
        // property names (an unquoted key makes the whole blob fail to
        // parse and silently drops every tag name on the next launch).
        juce::String json = "{";
        bool first = true;
        for (const auto& entry : tagNames)
        {
            if (! first)
                json += ",";
            first = false;
            json += "\"";
            json += juce::JSON::escapeString (entry.first);
            json += "\":\"";
            json += juce::JSON::escapeString (entry.second);
            json += "\"";
        }
        json += "}";

        props->setValue ("tagNames", json);
        props->saveIfNeeded();
    }
}

std::vector<SetlistEntry> BluePrinterAudioProcessor::getSetlists() const
{
    return setlists.all();
}

void BluePrinterAudioProcessor::armSetlistPersist()
{
    setlistPersistPending = true;
    setlistPersistDeadline = juce::Time::currentTimeMillis() + 500;
}

void BluePrinterAudioProcessor::flushSetlistPersist()
{
    if (! setlistPersistPending)
        return;

    setlistPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("setlists", setlists.toJson());
        props->saveIfNeeded();
    }
}

juce::String BluePrinterAudioProcessor::createSetlist (const juce::String& name, const std::vector<int>& ids)
{
    const auto id = setlists.create (name);
    if (id.isNotEmpty())
    {
        // 0065: the Song tab creates a setlist with its linked recordings in
        // section order. Skip invalid ids and duplicates; the plain
        // { name } payload leaves the setlist empty.
        for (int snippetId : ids)
            if (snippetId > 0 && library.findById (snippetId) != nullptr)
                setlists.addSnippet (id, snippetId);

        armSetlistPersist();
        listeners.call ([](Listener& l) { l.libraryChanged(); });
    }
    return id;
}

bool BluePrinterAudioProcessor::renameSetlist (const juce::String& id, const juce::String& name)
{
    if (! setlists.rename (id, name))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSetlist (const juce::String& id)
{
    if (! setlists.remove (id))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::addSnippetToSetlist (const juce::String& id, int snippetId)
{
    if (! setlists.addSnippet (id, snippetId))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::removeSnippetFromSetlist (const juce::String& id, int snippetId)
{
    if (! setlists.removeSnippet (id, snippetId))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::setSetlistOrder (const juce::String& id, const std::vector<int>& snippetIds)
{
    if (! setlists.setOrder (id, snippetIds))
        return false;
    armSetlistPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

void BluePrinterAudioProcessor::pruneSetlistsAgainstLibrary()
{
    std::vector<int> validIds;
    for (const auto& snippet : library.snapshot())
        validIds.push_back (snippet->id);

    if (setlists.prune (validIds))
        armSetlistPersist();
}

std::vector<Song> BluePrinterAudioProcessor::getSongs() const
{
    return songs.all();
}

void BluePrinterAudioProcessor::armSongPersist()
{
    songPersistPending = true;
    songPersistDeadline = juce::Time::currentTimeMillis() + 500;
}

void BluePrinterAudioProcessor::flushSongPersist()
{
    if (! songPersistPending)
        return;

    songPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("songs", songs.toJson());
        props->saveIfNeeded();
    }
}

bool BluePrinterAudioProcessor::saveSong (const Song& song)
{
    // Document saves are the frontend's only write path for text, chords and
    // section order. Takes and activeTakeId stay backend-owned so a save built
    // from a document that predates a capture/import/delete cannot undo it.
    const auto* stored = songs.findSanitised (song.id);
    if (! songs.upsert (SongStore::mergeFrontendDocument (song, stored)))
        return false;

    clearLastSaveError();
    armSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

void BluePrinterAudioProcessor::saveSongNow()
{
    songPersistPending = false;
    if (auto* props = getUserState())
    {
        props->setValue ("songs", songs.toJson());
        props->saveIfNeeded();
    }
    clearLastSaveError();
    // Echo the document so the frontend can settle its explicit Save state on
    // a real backend ack instead of guessing.
    listeners.call ([](Listener& l) { l.libraryChanged(); });
}
bool BluePrinterAudioProcessor::deleteSong (const juce::String& id)
{
    if (! songs.remove (id))
        return false;

    clearLastSaveError();
    if (songPlaybackSongId == id)
        stopSongPlayback();
    if (songCaptureSongId == id)
        clearSongCaptureContext();
    songAudio.deleteSongFolder (id);

    armSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

//==============================================================================
// Song v2 (0068): song-owned takes, in-tab fixed-length capture, whole-song
// monitor playback and mixdown export. All message-thread except the
// SongCapture audio-thread write and the playback render.
void BluePrinterAudioProcessor::clearSongCaptureContext()
{
    songCapture.cancel();
    songCaptureSongId.clear();
    songCaptureSectionId.clear();
    songCaptureBars = 0;
    songCaptureTarget = 0;
}

void BluePrinterAudioProcessor::startSongCapture (const juce::String& songId,
                                                  const juce::String& sectionId)
{
    // getWritePos() > 0 also covers the few milliseconds between the
    // audio-thread auto-stop and the timer that finalises the take.
    if (songCapture.isActive() || songCapture.getWritePos() > 0
        || takeRecorder.isActive() || looper.isActive())
        return;

    clearLastSaveError();

    if (recordBuffer == nullptr || maxRecordSamples <= 0)
    {
        lastSaveError = "The audio device is not ready yet. Open an audio device and press Record again.";
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    const auto* song = songs.find (songId);
    if (song == nullptr || song->sections.empty())
    {
        pendingSongNotice = "The song could not be found — reopen it and try again.";
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    const SongSection* section = nullptr;
    for (const auto& entry : song->sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr || section->bars <= 0)
    {
        pendingSongNotice = "The section could not be found — it may have been deleted.";
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // One capture at a time: stop every other monitor source.
    stopPlayback();
    takeRecorder.stopReview();
    stopMelodyPlayback();
    if (looper.isPlaying())
        setLooperPlaying (false);
    if (looper.isActive())
        setLooperRecording (false);
    stopSongPlayback();
    clearPracticeRunning();
    takeRecorder.stopReview();

    // The song owns the tempo/meter of its take.
    bpm.store (song->bpm, std::memory_order_release);
    timeSignatureNumerator.store (song->numerator, std::memory_order_release);
    timeSignatureDenominator.store (song->denominator, std::memory_order_release);

    const auto target = LooperGrid::computeFixedLengthSamples (
        section->bars, currentSampleRate, song->bpm, currentTimeSignature());
    if (target <= 0 || target > static_cast<int64_t> (maxRecordSamples))
    {
        lastSaveError = "This section is longer than 2:00 at this tempo. Shorten it or raise the tempo.";
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    songCaptureSongId = songId;
    songCaptureSectionId = sectionId;
    songCaptureBars = section->bars;
    songCaptureTarget = target;
    metronomePosition.store (0, std::memory_order_release);
    transportPosition.store (0, std::memory_order_release);
    armDryCapture();

    const int beats = countInBeats.load (std::memory_order_acquire);
    if (metronomeEnabled.load (std::memory_order_acquire) && beats > 0)
        songCapture.armCountIn (target, beats);
    else
        songCapture.armNow (target, effectiveLatencySamples.load (std::memory_order_acquire));

    updateClockRunState();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::stopSongCapture()
{
    if (! songCapture.isActive() && songCapture.getWritePos() <= 0)
        return;

    if (songCapture.isPreRollActive())
    {
        cancelSongCapture();
        return;
    }

    songCapture.stop();
    finaliseSongCapture (false);
}

void BluePrinterAudioProcessor::cancelSongCapture()
{
    if (! songCapture.isActive() && songCapture.getWritePos() <= 0)
        return;
    disarmDryCapture();
    clearSongCaptureContext();
    transportPosition.store (0, std::memory_order_release);
    metronomePosition.store (0, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

int BluePrinterAudioProcessor::getSongCaptureBar() const
{
    if (songCaptureTarget <= 0 || currentSampleRate <= 0.0)
        return 0;
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, bpm.load (std::memory_order_acquire), currentTimeSignature());
    if (bar <= 0)
        return 0;
    return static_cast<int> (songCapture.getWritePos() / bar);
}

int BluePrinterAudioProcessor::getSongCaptureCountInBeat() const
{
    if (! songCapture.isPreRollActive())
        return 0;

    const auto beat = LooperGrid::samplesPerBeat (
        currentSampleRate,
        bpm.load (std::memory_order_acquire),
        timeSignatureDenominator.load (std::memory_order_acquire));
    if (beat <= 0.0)
        return 1;
    return 1 + static_cast<int> (metronomePosition.load (std::memory_order_acquire) / beat);
}
void BluePrinterAudioProcessor::finaliseSongCapture (bool autoStopped)
{
    const auto songId = songCaptureSongId;
    const auto sectionId = songCaptureSectionId;
    const auto target = songCaptureTarget;
    const auto captured = autoStopped
        ? target
        : juce::jmin (target, songCapture.getWritePos());

    songCapture.stop();

    if (songId.isEmpty() || sectionId.isEmpty() || captured <= 0 || recordBuffer == nullptr)
    {
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // A tap shorter than half a bar is almost always a mistake; discard it
    // with an explanation instead of silently losing the take.
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, bpm.load (std::memory_order_acquire), currentTimeSignature());
    if (bar > 0 && captured < bar / 2)
    {
        pendingSongNotice = "Section capture was too short to keep (under half a bar). "
                            "Record at least half a bar, or let it run to the end.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    std::shared_ptr<juce::AudioBuffer<float>> takeAudio;
    std::shared_ptr<juce::AudioBuffer<float>> dryAudio;
    {
        const juce::ScopedLock sl (recordLock);
        takeAudio = CaptureCopy::copyRegion (*recordBuffer, 0, static_cast<int> (captured));
    }
    dryAudio = extractCapturedDry (captured);

    if (takeAudio == nullptr)
    {
        pendingSongNotice = "The section capture could not be read — nothing was saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    const auto* existing = songs.find (songId);
    if (existing == nullptr)
    {
        pendingSongNotice = "The song was removed while recording — the take was not saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
    {
        pendingSongNotice = "The section was removed while recording — the take was not saved.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    juce::String takeId;
    for (int n = 1; n < 10000; ++n)
    {
        const auto candidate = "t" + juce::String (n);
        const bool taken = std::any_of (section->takes.begin(), section->takes.end(),
                                        [&candidate] (const SongTake& t) { return t.id == candidate; });
        if (! taken)
        {
            takeId = candidate;
            break;
        }
    }
    if (takeId.isEmpty())
    {
        pendingSongNotice = "This section has no free take slot — delete a take first.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    juce::String relativeFile, error;
    if (! songAudio.writeTake (songId, sectionId, takeId, *takeAudio,
                               currentSampleRate, relativeFile, error))
    {
        lastSaveError = error;
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    SongTake take;
    take.id = takeId;
    take.file = relativeFile;
    if (dryAudio != nullptr && dryAudio->getNumSamples() > 0)
    {
        juce::String dryRel, dryErr;
        if (songAudio.writeDryTake (songId, sectionId, takeId, *dryAudio,
                                    currentSampleRate, dryRel, dryErr))
            take.dryFile = dryRel;
    }
    take.lengthSamples = takeAudio->getNumSamples();
    take.sampleRate = currentSampleRate;
    take.bars = section->bars;
    take.recordedBpm = updated.bpm;
    take.createdAt = juce::Time::getCurrentTime();

    if (static_cast<int> (section->takes.size()) >= SongStore::maxTakesPerSection)
    {
        // Bounded: the oldest take goes (its file is kept on disk so a
        // user who deletes a newer one can still find it in the folder; the
        // document only references the kept takes).
        const SongTake dropped = section->takes.front();
        section->takes.erase (section->takes.begin());
        songAudio.trashTake (songId, dropped);
    }
    section->takes.push_back (take);
    section->activeTakeId = take.id;

    if (! songs.upsert (updated))
    {
        songAudio.deleteTake (songId, take);
        lastSaveError = "Could not add the take to the song.";
        clearSongCaptureContext();
        listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        return;
    }

    flushSongPersist();
    clearSongCaptureContext();
    listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
}
bool BluePrinterAudioProcessor::setSongTakeActive (const juce::String& songId,
                                                   const juce::String& sectionId,
                                                   const juce::String& takeId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    const bool exists = std::any_of (section->takes.begin(), section->takes.end(),
                                     [&takeId] (const SongTake& t) { return t.id == takeId; });
    if (! exists)
        return false;

    section->activeTakeId = takeId;
    if (! songs.upsert (updated))
        return false;

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSongTake (const juce::String& songId,
                                                const juce::String& sectionId,
                                                const juce::String& takeId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    auto it = std::find_if (section->takes.begin(), section->takes.end(),
                            [&takeId] (const SongTake& t) { return t.id == takeId; });
    if (it == section->takes.end())
        return false;

    const SongTake removed = *it;
    section->takes.erase (it);
    if (section->activeTakeId == takeId)
        section->activeTakeId = section->takes.empty() ? juce::String() : section->takes.back().id;

    if (! songs.upsert (updated))
        return false;

    songAudio.deleteTake (songId, removed);
    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::importSongTake (const juce::String& songId,
                                                const juce::String& sectionId,
                                                int snippetId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    auto snippet = library.findById (snippetId);
    if (snippet == nullptr || snippet->audio == nullptr || snippet->audio->getNumSamples() <= 0)
    {
        lastSaveError = "The library recording could not be read.";
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return false;
    }

    Song updated = *existing;
    SongSection* section = nullptr;
    for (auto& entry : updated.sections)
        if (entry.id == sectionId)
            section = &entry;
    if (section == nullptr)
        return false;

    juce::String takeId;
    for (int n = 1; n < 10000; ++n)
    {
        const auto candidate = "t" + juce::String (n);
        const bool taken = std::any_of (section->takes.begin(), section->takes.end(),
                                        [&candidate] (const SongTake& t) { return t.id == candidate; });
        if (! taken)
        {
            takeId = candidate;
            break;
        }
    }

    juce::String relativeFile, error;
    if (takeId.isEmpty()
        || ! songAudio.writeTake (songId, sectionId, takeId, *snippet->audio,
                                  snippet->sampleRate > 0.0 ? snippet->sampleRate : currentSampleRate,
                                  relativeFile, error))
    {
        if (error.isNotEmpty())
            lastSaveError = error;
        listeners.call ([](Listener& l) { l.libraryChanged(); });
        return false;
    }

    if (section->snippetId == snippet->id)
    {
        section->snippetId = 0;
        section->recordedBpm = 0.0f;
        section->recordedBars = 0;
    }

    SongTake take;
    take.id = takeId;
    take.file = relativeFile;
    take.lengthSamples = snippet->audio->getNumSamples();
    take.sampleRate = snippet->sampleRate > 0.0 ? snippet->sampleRate : currentSampleRate;
    take.bars = section->bars;
    take.recordedBpm = 0.0f;
    take.sourceSnippetId = snippet->id;
    take.createdAt = juce::Time::getCurrentTime();

    if (static_cast<int> (section->takes.size()) >= SongStore::maxTakesPerSection)
    {
        const SongTake dropped = section->takes.front();
        section->takes.erase (section->takes.begin());
        songAudio.trashTake (songId, dropped);
    }
    section->takes.push_back (take);
    section->activeTakeId = take.id;

    if (! songs.upsert (updated))
    {
        songAudio.deleteTake (songId, take);
        return false;
    }

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteSongSection (const juce::String& songId,
                                                   const juce::String& sectionId)
{
    const auto* existing = songs.find (songId);
    if (existing == nullptr)
        return false;

    Song updated = *existing;
    auto it = std::find_if (updated.sections.begin(), updated.sections.end(),
                            [&sectionId] (const SongSection& s) { return s.id == sectionId; });
    if (it == updated.sections.end())
        return false;

    for (const auto& take : it->takes)
        songAudio.trashTake (songId, take);

    updated.sections.erase (it);
    if (! songs.upsert (updated))
        return false;

    if (songPlaying.load (std::memory_order_acquire) && songPlaybackSongId == songId)
        stopSongPlayback();

    clearLastSaveError();
    flushSongPersist();
    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}
bool BluePrinterAudioProcessor::buildSongMix (const Song& song, int fromSectionIndex,
                                              std::shared_ptr<const juce::AudioBuffer<float>>& outMix,
                                              int64_t& outStart, juce::String& outError)
{
    outMix.reset();
    outStart = 0;
    outError.clear();

    if (currentSampleRate <= 0.0 || song.sections.empty())
    {
        outError = "The song has no sections.";
        return false;
    }

    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, song.bpm,
        { song.numerator, song.denominator });
    if (bar <= 0)
    {
        outError = "The song tempo is not valid.";
        return false;
    }

    int totalBars = 0;
    for (const auto& section : song.sections)
        totalBars += juce::jmax (1, section.bars);

    const auto totalSamples = static_cast<int64_t> (totalBars) * bar;
    const int channels = juce::jmax (1, getTotalNumOutputChannels());
    const auto bytes = totalSamples * channels * static_cast<int64_t> (sizeof (float));
    constexpr int64_t maxPlaybackBytes = 256LL * 1024LL * 1024LL;
    if (bytes > maxPlaybackBytes || totalSamples <= 0
        || totalSamples > static_cast<int64_t> ((std::numeric_limits<int>::max)()))
    {
        outError = "This song is too long for one-pass playback. Audition sections or export from a shorter arrangement.";
        return false;
    }

    auto mix = std::make_shared<juce::AudioBuffer<float>> (channels, static_cast<int> (totalSamples));
    mix->clear();

    int64_t sectionStart = 0;
    for (int index = 0; index < static_cast<int> (song.sections.size()); ++index)
    {
        const auto& section = song.sections[static_cast<size_t> (index)];
        const auto sectionLength = static_cast<int64_t> (juce::jmax (1, section.bars)) * bar;

        const SongTake* take = nullptr;
        for (const auto& candidate : section.takes)
            if (candidate.id == section.activeTakeId)
                take = &candidate;

        if (take != nullptr)
        {
            std::shared_ptr<juce::AudioBuffer<float>> audio;
            double rate = 0.0;
            std::vector<float> peaks;
            juce::String error;
            if (songAudio.loadTake (song.id, *take, currentSampleRate, audio, rate, peaks, error)
                && audio != nullptr)
            {
                const int toCopy = static_cast<int> (juce::jmin (
                    static_cast<int64_t> (audio->getNumSamples()), sectionLength,
                    totalSamples - sectionStart));
                const int copyChannels = juce::jmin (channels, audio->getNumChannels());
                for (int ch = 0; ch < copyChannels; ++ch)
                    mix->copyFrom (ch, static_cast<int> (sectionStart), *audio, ch, 0, toCopy);
            }
        }

        sectionStart += sectionLength;
    }

    const int startIndex = juce::jlimit (0, static_cast<int> (song.sections.size()) - 1,
                                         fromSectionIndex < 0 ? 0 : fromSectionIndex);
    int64_t start = 0;
    for (int i = 0; i < startIndex; ++i)
        start += static_cast<int64_t> (juce::jmax (1, song.sections[static_cast<size_t> (i)].bars)) * bar;

    outStart = start;
    outMix = mix;
    return true;
}

bool BluePrinterAudioProcessor::setSongPlaying (bool enabled, const juce::String& songId,
                                                int fromSectionIndex, bool loopSection,
                                                juce::String* outError)
{
    if (songCapture.isActive())
    {
        if (outError != nullptr)
            *outError = "Stop the section capture first.";
        return false;
    }
    if (! enabled)
    {
        stopSongPlayback();
        return true;
    }

    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        if (outError != nullptr)
            *outError = "The song was not found.";
        return false;
    }

    std::shared_ptr<const juce::AudioBuffer<float>> mix;
    int64_t start = 0;
    juce::String error;
    if (! buildSongMix (*song, fromSectionIndex, mix, start, error))
    {
        if (outError != nullptr)
            *outError = error;
        return false;
    }

    stopSongPlayback();
    stopPlayback();
    takeRecorder.stopReview();
    stopMelodyPlayback();
    if (looper.isPlaying())
        setLooperPlaying (false);
    clearPracticeRunning();

    const int index = juce::jlimit (0, static_cast<int> (song->sections.size()) - 1,
                                    fromSectionIndex < 0 ? 0 : fromSectionIndex);
    const auto bar = LooperGrid::computeFixedLengthSamples (
        1, currentSampleRate, song->bpm,
        { song->numerator, song->denominator });
    const auto loopEnd = start + static_cast<int64_t> (juce::jmax (1, song->sections[static_cast<size_t> (index)].bars)) * bar;

    // Publish the mix, loop bounds and start as one immutable run. The audio
    // thread only adopts it once songRunGeneration names it and seeds its
    // position from startSample, so an old run can never pair with the new
    // bounds/position.
    const auto generation = songNextRunGeneration++;
    auto snapshot = std::make_shared<SongPlaybackSnapshot>();
    snapshot->audio = std::move (mix);
    snapshot->startSample = start;
    snapshot->loopStart = start;
    snapshot->loopEnd = loopEnd;
    snapshot->loopSection = loopSection;
    snapshot->generation = generation;
    publishSongPlaybackSnapshot (std::move (snapshot));

    songRunGeneration.store (generation, std::memory_order_release);
    songLoopSection.store (loopSection, std::memory_order_release);
    songPlayPos.store (start, std::memory_order_release);
    songSectionIndex.store (index, std::memory_order_release);
    songPlaybackSongId = songId;
    metronomePosition.store (start, std::memory_order_release);
    transportPosition.store (start, std::memory_order_release);

    songPlaying.store (true, std::memory_order_release);
    listeners.call ([](Listener& l) { l.transportChanged(); });
    return true;
}

void BluePrinterAudioProcessor::stopSongPlayback()
{
    const bool wasPlaying = songPlaying.exchange (false, std::memory_order_acq_rel);
    songPlayPos.store (0, std::memory_order_release);
    songSectionIndex.store (-1, std::memory_order_release);
    if (wasPlaying)
        listeners.call ([](Listener& l) { l.transportChanged(); });
}

bool BluePrinterAudioProcessor::exportSongMixdown (const juce::String& songId,
                                                   const juce::File& target,
                                                   juce::String& outError)
{
    outError.clear();
    const auto* song = songs.find (songId);
    if (song == nullptr)
    {
        outError = "The song was not found.";
        return false;
    }

    std::shared_ptr<const juce::AudioBuffer<float>> mix;
    int64_t start = 0;
    if (! buildSongMix (*song, -1, mix, start, outError) || mix == nullptr)
        return false;

    if (! target.getParentDirectory().createDirectory())
    {
        outError = "Could not create the export folder.";
        return false;
    }

    std::unique_ptr<juce::FileOutputStream> stream (target.createOutputStream());
    if (stream == nullptr)
    {
        outError = "Could not open the export file.";
        return false;
    }

    juce::WavAudioFormat wav;
    auto* rawStream = stream.get();
    std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
        rawStream, currentSampleRate,
        static_cast<unsigned int> (mix->getNumChannels()), 24, {}, 0));
    if (writer == nullptr)
    {
        outError = "Could not create a WAV writer.";
        return false;
    }

    // createWriterFor takes ownership only on success; the stream
    // unique_ptr closes it on the failure path above.
    stream.release();

    if (! writer->writeFromAudioSampleBuffer (*mix, 0, mix->getNumSamples()))
    {
        outError = "Could not write the mixdown.";
        return false;
    }

    return true;
}
void BluePrinterAudioProcessor::pruneSongsAgainstLibrary()
{
    std::vector<int> validIds;
    for (const auto& snippet : library.snapshot())
        validIds.push_back (snippet->id);

    if (songs.prune (validIds))
        armSongPersist();
}

int BluePrinterAudioProcessor::getSavedEditorWidth()
{
    if (auto* props = getUserState())
        return props->getIntValue ("editorWidth", 0);
    return 0;
}

int BluePrinterAudioProcessor::getSavedEditorHeight()
{
    if (auto* props = getUserState())
        return props->getIntValue ("editorHeight", 0);
    return 0;
}

void BluePrinterAudioProcessor::saveEditorSize (int width, int height)
{
    if (auto* props = getUserState())
    {
        props->setValue ("editorWidth", width);
        props->setValue ("editorHeight", height);
        props->saveIfNeeded();
    }
}

juce::String BluePrinterAudioProcessor::getLastChainRestoreError() const
{
    return lastChainRestoreError;
}

juce::File BluePrinterAudioProcessor::getDiagnosticsFolder() const
{
    return juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
               .getChildFile ("Retrokielto");
}

juce::String BluePrinterAudioProcessor::buildDiagnosticsReport()
{
    const auto folder = getDiagnosticsFolder();

    juce::String report;
    report << "BluePrinter diagnostics report\n";
    report << "Generated: " << juce::Time::getCurrentTime().toString (true, true) << "\n";
    report << "Version: " << JucePlugin_VersionString << "\n";
    report << "OS: " << juce::SystemStats::getOperatingSystemName()
           << (juce::SystemStats::isOperatingSystem64Bit() ? " (64-bit)" : " (32-bit)") << "\n";
    report << "CPU: " << juce::SystemStats::getCpuModel()
           << ", " << juce::SystemStats::getNumCpus() << " logical cores\n\n";

    // Settings summary. Counts only: no audio, no personal file paths
    // beyond the crash-info module paths (which are Program Files).
    int chainCount = 0;
    {
        const juce::ScopedLock sl (chainLock);
        chainCount = static_cast<int> (chains.size());
    }

    const bool libraryFolderSet = [this]
    {
        if (auto* props = getUserState())
            return props->getValue ("libraryFolder").isNotEmpty();
        return false;
    }();

    report << "Settings summary\n";
    report << "  Chains: " << chainCount << "\n";
    report << "  Snippets in memory: " << static_cast<int> (library.snapshot().size()) << "\n";
    report << "  Library folder set: " << (libraryFolderSet ? "yes" : "no") << "\n";

    {
        juce::StringArray quarantine;
        if (auto* props = getUserState())
        {
            const auto parsed = juce::JSON::parse (props->getValue ("pluginQuarantine"));
            if (auto* arr = parsed.getArray())
                for (const auto& v : *arr)
                    quarantine.addIfNotAlreadyThere (v.toString().trim());
        }

        report << "  Quarantined plugins: "
               << (quarantine.isEmpty() ? "none" : quarantine.joinIntoString (", ")) << "\n";
    }

    report << "\nLast chain-restore error\n";
    report << "  " << (lastChainRestoreError.isNotEmpty() ? lastChainRestoreError : "(none)") << "\n";

    report << "\nCrash diagnostics in " << folder.getFullPathName() << "\n";

    const auto appendCrashFile = [&report, &folder] (const juce::String& name)
    {
        const auto file = folder.getChildFile (name);
        report << "\n--- " << name << " ---\n";
        if (file.existsAsFile())
        {
            report << file.loadFileAsString();
            if (! report.endsWithChar ('\n'))
                report << "\n";
        }
        else
        {
            report << "(not present)\n";
        }
    };

    appendCrashFile ("crash-info.txt");
    for (int i = 1; i <= 3; ++i)
        appendCrashFile ("crash-info." + juce::String (i) + ".txt");

   #if JUCE_WINDOWS
    report << "\nFor full crash dumps, run an elevated (Administrator) Command Prompt:\n";
    report << "  reg add \"HKLM\\SOFTWARE\\Microsoft\\Windows\\Windows Error Reporting\\LocalDumps\\BluePrinter.exe\""
              " /v DumpFolder /t REG_EXPAND_SZ /d C:\\BluePrinterDumps"
              " /v DumpType /t REG_DWORD /d 2 /v DumpCount /t REG_DWORD /d 10 /f\n";
    report << "then open the .dmp in WinDbg with the matching build's PDB/MAP.\n";
   #else
    report << "\nFor full crash dumps, enable core dumps (ulimit -c unlimited) or use the\n";
    report << "system crash reporter; symbolicate the backtrace addresses against the\n";
    report << "matching build's debug symbols.\n";
   #endif

    return report;
}

// Applies the saved chain bundle. The library prefilter, chain construction,
// format migration and id de-duplication live in ChainStatePersistence; this
// method wraps them with the self-heal plan, the restore guard and the
// crash-marker lifecycle. `outError` accumulates any skipped-plugin errors.

void BluePrinterAudioProcessor::applyChainState (const juce::var& state, juce::String& outError)
{
    if (! state.isObject())
        return;

    // Self-healing restore. RestoreSelfHeal decides (once per launch)
    // whether the saved state blobs are trusted, writes the crash marker, and
    // reads the crash diagnostics that name a suspect plugin; the driver
    // below quarantines whatever they name instead of instantiating it again.
    bool restoreStateBlobs = true;
    if (auto* props = getUserState())
    {
        const auto plan = restoreSelfHeal.plan (*props, userStateMtimeAtLaunch);
        restoreStateBlobs = plan.blobsAllowed;
        // Self-heal mode: either the blobs were skipped or a plugin was
        // quarantined, so the in-memory chains hold defaults. While true,
        // getStateInformation omits pluginChains (see there); cleared on the
        // first real user mutation (persistPluginChain).
        stateRestoreSkippedThisLaunch.store (plan.selfHeal, std::memory_order_relaxed);
    }
    restoreSelfHeal.resetSkipped();
    // Shared by all chains (setChainState reads it via the library), so
    // chains created later in this restore inherit the setting.
    vst3Library.setSkipStateRestore (! restoreStateBlobs);

    // Keep the deferred-restore driver (timerCallback) paused while a
    // restore is in progress: clearChains() below retires the old chains
    // (the audio thread may still hold them) and a load finalising into one
    // of them would be pointless. In the standalone both restores complete
    // before the message loop starts pumping, so the driver only ever sees
    // the settled state.
    restoreActive = true;

    // Suppress persistence for the whole restore. clearChains() and the
    // per-chain setChainState() fire onChanged, which would otherwise
    // echo the mid-restore (partial/empty) state back into the
    // properties file — the standalone wrapper calls setStateInformation
    // at startup (reloadPluginState), and without this guard that echo
    // wiped the saved chains on every launch. Nested suppression is
    // fine (restoreSavedPluginChains also sets the flag).
    const bool wasPersisting = persistingPluginChain.load (std::memory_order_acquire);
    persistingPluginChain.store (true, std::memory_order_release);

    chainStatePersistence->applyState (state, outError);

    restoreActive = false;

    persistingPluginChain.store (wasPersisting, std::memory_order_release);

    // Crash-marker lifecycle. The marker was set above and must stay
    // set until the WHOLE restore has completed. When saved slots load
    // deferred — one per timer tick, AFTER this function returns (the
    // normal case) — a crash in one of those loads (e.g. an Archetype
    // "X" amp sim dying in setStateInformation) leaves the marker set
    // so the next launch skips the state blobs. Clearing it here while
    // slots are still queued made the same crashing blob apply on
    // every launch: crash, clear-marker, crash again. Only clear
    // immediately when nothing is deferred; otherwise the timer driver
    // clears it once the deferred restore drains.
    if (! isChainRestoreInProgress())
    {
        restoreRequestedThisSession = false;
        // The crash op names the last restore step; once the restore has
        // drained it is stale — a crash later in the session (device
        // start, plugin audio) would otherwise be misattributed to a
        // restore slot and quarantine an innocent plugin on the next
        // launch. Reset it with the restore.
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
        // Same for the persisted load-op: nothing is loading anymore, so
        // a crash later in the session must not quarantine the last
        // successfully loaded slot.
        notifyPluginLoadFinished();
        if (auto* props = getUserState())
            RestoreSelfHeal::clearCrashMarker (*props);
    }
    else
    {
        restoreRequestedThisSession = true;
    }
}

void BluePrinterAudioProcessor::clearLastChainRestoreError()
{
    lastChainRestoreError.clear();
}

//==============================================================================
// Plugin quarantine (see isPluginQuarantined in the header).

bool BluePrinterAudioProcessor::isPluginQuarantined (const juce::String& fileName)
{
    if (auto* props = getUserState())
        return restoreSelfHeal.isQuarantined (*props, fileName);
    return false;
}

void BluePrinterAudioProcessor::clearPluginQuarantineForFile (const juce::String& fileName)
{
    if (auto* props = getUserState())
        restoreSelfHeal.clearQuarantineForFile (*props, fileName);
}

juce::var BluePrinterAudioProcessor::getPluginQuarantineSnapshot()
{
    if (auto* props = getUserState())
        return restoreSelfHeal.quarantineSnapshot (*props);
    return juce::var (juce::Array<juce::var>());
}

void BluePrinterAudioProcessor::notifyPluginLoadStarting (const juce::String& fileName)
{
    if (auto* props = getUserState())
        RestoreSelfHeal::notifyLoadStarting (*props, fileName);
}

void BluePrinterAudioProcessor::notifyPluginLoadFinished()
{
    if (auto* props = getUserState())
        RestoreSelfHeal::notifyLoadFinished (*props);
}

// Fold a skipped (quarantined) plugin into the restore error the UI
// shows, with the remedy spelled out.
void BluePrinterAudioProcessor::recordQuarantinedSkip (const juce::String& fileName, const juce::String& pluginName)
{
    lastChainRestoreError = restoreSelfHeal.recordSkipped (fileName, pluginName);
}

//==============================================================================
void BluePrinterAudioProcessor::timerCallback()
{
    // timerCallback calls this to reclaim chains/slots that were removed
    // long enough ago, so the audio thread can't still be referencing them.
    // This is the only place a removed PluginChain (or a removed slot's
    // plugin) is destroyed, so it always happens on the message thread.
    collectRetiredChains();
    collectRetiredSongPlaybacks();
    collectRetiredClickBuffers();
    collectRetiredPlaybackSnippets();

    // Commit any live MIDI keyboard notes captured in Jam Mode (0077).
    if (stepSequencer.drainRecordedNotes())
        listeners.call ([](Listener& l) { l.jamStateChanged(); });

    // Host-reported plugin delay compensation (0046): the audio thread
    // publishes the effective uniform latency; report it to the host only
    // when it changes, and only from this message-thread timer (never from
    // processBlock).
    {
        const int target = effectiveLatencySamples.load (std::memory_order_acquire);
        if (target != reportedLatencySamples)
        {
            reportedLatencySamples = target;
            setLatencySamples (target);
        }
    }

    // Fixed-length looper capture (0022): the audio thread stopped writing
    // at the target and flagged us. Finalise on the message thread so the
    // buffer trim, peak refresh, MIDI-clock update and listeners all run
    // off the audio thread.
    if (songCapture.consumeAutoStop())
        finaliseSongCapture (true);

    if (looper.consumeAutoStopPending())
        setLooperRecording (false);

    // Stage Mode MIDI Learn & footswitch trigger dispatch (0071).
    {
        MidiControllerMap::Binding learned;
        if (midiControllerMap.consumeLearned (learned))
        {
            persistLiveMidiBindings();
            listeners.call ([](Listener& l) { l.liveStateChanged(); });
        }
        juce::String triggeredAction;
        while (midiControllerMap.popTriggeredAction (triggeredAction))
            handleLiveMidiAction (triggeredAction);
    }

    // Flush the debounced chain save once it has been quiet for 500 ms.
    if (chainPersistPending.load (std::memory_order_acquire)
        && juce::Time::currentTimeMillis() >= chainPersistDeadline.load (std::memory_order_acquire))
        flushPendingChainPersist();

    // Flush the debounced tag-name save the same way — never inside the
    // WebView2 event dispatch that armed it.
    if (tagPersistPending && juce::Time::currentTimeMillis() >= tagPersistDeadline)
        flushTagNamePersist();

    // Same for the named setlists (0035) and songs (0065).
    if (setlistPersistPending && juce::Time::currentTimeMillis() >= setlistPersistDeadline)
        flushSetlistPersist();
    if (songPersistPending && juce::Time::currentTimeMillis() >= songPersistDeadline)
        flushSongPersist();

    // Flush the debounced snippet-gain save (Gain knob drags).
    if (snippetGainPersistPending
        && juce::Time::currentTimeMillis() >= snippetGainPersistDeadline)
        flushSnippetGainPersist();

    // Deferred chain restore. Saved plugin slots are queued as pending
    // slots by setChainState and loaded here, ONE per timer tick (i.e.
    // one per message-loop turn). Loading them synchronously inside the
    // restore kept the message thread inside plugin code for hundreds
    // of ms; a window message the plugins queue during their own setup
    // (their windows are created at instantiation) then got dispatched
    // reentrantly and crashed some plugins — Neural DSP "X" amp sims
    // died with a heap fault in the first instance's window proc. One
    // slot per loop turn gives every plugin an idle gap for its pending
    // messages to fire safely before the next plugin is created.
    if (pendingPluginLoads.load (std::memory_order_acquire) == 0 && ! restoreActive)
    {
        // Apply the previous slot's saved state FIRST — strictly serialized,
        // NEVER overlapped with the next slot's createPluginInstance on the
        // apartment thread. Overlapping setStateInformation (main thread) with
        // createPluginInstance (apartment thread) entered the exact same VST3
        // DLL concurrently when the same plugin (e.g. Archetype Cory Wong X)
        // was hosted on two different chains, causing a heap fault in ntdll /
        // USER32. Returning after applying the state also leaves an idle pump
        // gap before the next plugin instantiates.
        if (pendingStateApply != nullptr)
        {
            auto apply = std::move (pendingStateApply);
            if (auto* chain = getChainById (apply->chainId))
            {
                if (auto* plugin = chain->getPlugin (apply->slotIndex))
                {
                    BluePrinterAudioProcessor::setCrashOp ("restoring plugin state (setStateInformation)",
                                                           plugin->getName().toRawUTF8());
                    plugin->setStateInformation (apply->state.getData(),
                                                 static_cast<int> (apply->state.getSize()));
                    BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
                }
            }
            // Brief settle gap so the apartment thread can drain any USER32 /
            // internal timer messages queued by setStateInformation before the
            // next plugin instantiates (critical when a second instance of the
            // same VST3 DLL is next in another chain).
            nextPluginLoadAfterMs = juce::Time::currentTimeMillis() + 250;
            return;
        }

        if (juce::Time::currentTimeMillis() < nextPluginLoadAfterMs)
            return;

        PluginChain* target = nullptr;
        for (auto& chain : chains)
        {
            if (chain->hasPendingSlots())
            {
                target = chain.get();
                break;
            }
        }

        if (target != nullptr)
        {
            auto slot = target->popPendingSlot();
            // Copy the file BEFORE any lambda capture moves the slot
            // (see the MSVC evaluation-order note below).
            const auto slotFile = slot.file;
            const auto slotPluginId = slot.pluginId;

            // Quarantine: a plugin that crashed the app on a previous
            // launch is never instantiated again until the user re-adds
            // it manually (addVst3FromPath clears the entry first). The
            // chainRestoreCrashed marker alone can't defuse this crash
            // class — it skips state blobs, but the Neural DSP "X" heap
            // faults happen in createPluginInstance/prepareToPlay,
            // before any state is applied. On a crash launch the
            // plugins named in crash-info.txt AND in the persisted
            // lastPluginLoadOp (covers fail-fast crashes that never
            // reach the exception filter) join the quarantine here, so
            // the very next pop can't re-run them either.
            const auto slotFileName = slotFile.getFileName();
            const auto matchDetail = [&slotFileName, &slot] (const juce::String& detail)
            {
                return detail.isNotEmpty()
                    && (detail.equalsIgnoreCase (slotFileName)
                        || (slot.name.isNotEmpty() && detail.equalsIgnoreCase (slot.name)));
            };
            const bool matchesLastCrash = matchDetail (restoreSelfHeal.getCrashDetail())
                                       || matchDetail (restoreSelfHeal.getLoadOpDetail());
            if (isPluginQuarantined (slotFileName) || matchesLastCrash)
            {
                if (matchesLastCrash && ! isPluginQuarantined (slotFileName))
                {
                    if (auto* props = getUserState())
                        restoreSelfHeal.addQuarantined (*props, slotFileName);
                }
                recordQuarantinedSkip (slotFileName, slot.name);
                listeners.call ([this] (Listener& l) { l.pluginChainChanged(); });
                // Slot intentionally dropped — the next tick pops the
                // next pending one and the restore drains without it.
            }
            // exists() (not existsAsFile()): a saved slot may reference
            // a .vst3 bundle directory (its binary lives under
            // Contents/x86_64-win/) rather than a loose binary file.
            else if (slotFile.exists())
            {
                pendingPluginLoads.store (1, std::memory_order_release);
                const auto chainId = target->getChainId();
                // Record the plugin about to load in the properties file
                // so even an unrecorded fail-fast mid-load leaves a
                // quarantinable suspect for the next launch.
                notifyPluginLoadStarting (slotFileName);
                // 30 s per slot: heavy amp sims (Neural DSP "X" etc.)
                // can take a long time to instantiate on a cold start,
                // and a timeout here silently drops the plugin.
                target->addPluginAsync (slotFile, 30000,
                    [this, chainId, slot = std::move (slot)] (int slotIndex,
                                                              const juce::String&,
                                                              const juce::String&,
                                                              bool) mutable
                    {
                        pendingPluginLoads.store (0, std::memory_order_release);
                        // The load really finished (timeouts leave the
                        // worker running and are NOT cleared).
                        if (slotIndex >= 0)
                            notifyPluginLoadFinished();
                        auto* chain = getChainById (chainId);
                        if (chain == nullptr || slotIndex < 0)
                            return;

                        chain->setBypass (slotIndex, slot.bypassed);

                        // Queue the saved state blob for the NEXT
                        // message-loop turn instead of applying it
                        // here. This callback runs on the message
                        // thread right after the plugin's window was
                        // created (on the load worker), with its queued
                        // window messages still undispatched; poking
                        // setStateInformation then made some plugins
                        // run their window proc reentrantly and die
                        // with a heap fault (Neural DSP "X" amp sims).
                        // One idle loop turn puts the pump between the
                        // window's creation and the state poke.
                        if (slot.stateBase64.isNotEmpty()
                            && ! vst3Library.getSkipStateRestore())
                        {
                            juce::MemoryBlock stateData;
                            if (stateData.fromBase64Encoding (slot.stateBase64))
                                pendingStateApply = std::make_unique<PendingStateApply> (
                                    PendingStateApply { chainId, slotIndex, std::move (stateData) });
                        }
                        else
                        {
                            // Even without a state blob, give the apartment a
                            // short settle window before instantiating another
                            // plugin (e.g. a second instance of the same DLL).
                            nextPluginLoadAfterMs = juce::Time::currentTimeMillis() + 250;
                        }

                        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
                    },
                    slotPluginId);
            }
        }
    }

    // Crash-marker lifecycle (see applyChainState): the marker stays
    // set while the deferred restore has anything queued and is
    // cleared here once it has fully drained — a crash at any point
    // (instantiation or state apply) leaves it set, so the next launch
    // self-heals by loading plugins with defaults.
    if (restoreRequestedThisSession && ! isChainRestoreInProgress())
    {
        restoreRequestedThisSession = false;
        // Same stale-op reset as above (this is the no-deferred-loads
        // path inside applyChainState itself).
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");
        notifyPluginLoadFinished();
        if (auto* props = getUserState())
            RestoreSelfHeal::clearCrashMarker (*props);

        // The deferred restore has fully drained: push a fresh chain
        // snapshot so the frontend learns restoring == false and the
        // splash can leave the "Applying saved state" tail. Nothing else
        // fires pluginChainChanged after the last slot's state is
        // applied, so without this the UI is left holding a stale
        // restoring == true snapshot and the splash lingers even though
        // the restore is actually done.
        listeners.call ([](Listener& l) { l.pluginChainChanged(); });
    }

    if (takeRecorder.consumeFinalizePending())
        finalizeRecordingOnMessageThread();

    // Peak meter decay.
    inputMeter.decayPeak();
    recordMeter.decayPeak();
    outputMeter.decayPeak();
    loopPlayMeter.decayPeak();

    // The loop level is only written by the audio thread while the loop
    // plays, so let it fall to zero here once playback stops.
    if (! looper.isPlaying()
        && loopPlayMeter.getLevel() > 0.001f)
        loopPlayMeter.decayLevel (0.85f);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::finalizeRecordingOnMessageThread()
{
    // The take ended (possibly by filling the max-length buffer on the
    // audio thread): release the clock if no other source wants it, and
    // drop any unconsumed capture cursor offset (0046).
    takeCaptureSkipRemaining.store (0, std::memory_order_release);
    updateClockRunState();

    if (recordBuffer == nullptr)
        return;

    // Overdub finalize: the input captured after the selected take is
    // wrap-mixed into it and the take is replaced in place (same id).
    if (takeRecorder.consumeOverdubCapture())
    {
        stemCapture.clear();
        const auto takeLen = takeRecorder.getSelectedTakeLength();
        int layerEnd = 0;
        {
            const juce::ScopedLock sl (recordLock);
            layerEnd = static_cast<int> (takeRecorder.getWritePos());
            takeRecorder.resetWritePos();
        }

        takeRecorder.stopReview();
        takeRecorder.resetOverdubMonitor();

        const auto layerLength = static_cast<int64_t> (layerEnd) - takeLen;
        if (takeLen > 0 && layerLength > 0)
        {
            const auto trimStart = takeRecorder.getTrimStart();
            const auto trimLength = takeRecorder.getTrimEnd() - trimStart;
            mixOverdubLayer (trimStart, trimLength, takeLen, layerLength, recordMeter);

            std::shared_ptr<juce::AudioBuffer<float>> mixed;
            {
                const juce::ScopedLock sl (recordLock);
                mixed = CaptureCopy::copyRegion (*recordBuffer, 0, takeLen);
            }
            if (mixed != nullptr)
            {
                // Compute the peaks BEFORE moving the buffer (MSVC evaluates
                // argument order in an unspecified order).
                auto peaks = SnippetLibrary::computePeaks (*mixed, 256);
                takeRecorder.replaceSelectedTake (std::move (mixed), takeLen, std::move (peaks));
                invalidateTakeMelody (takeRecorder.getSelectedTakeId());
            }
        }

        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    // A finished take is copied out of the shared record buffer into its own
    // audio and appended to the stack. It is not saved automatically — the
    // user reviews/replays, then saves or deletes it.
    int captured = 0;
    {
        const juce::ScopedLock sl (recordLock);
        captured = static_cast<int> (takeRecorder.getWritePos());
        takeRecorder.resetWritePos();
        if (captured <= 0)
            return;
    }

    std::shared_ptr<juce::AudioBuffer<float>> audio;
    {
        const juce::ScopedLock sl (recordLock);
        audio = CaptureCopy::copyRegion (*recordBuffer, 0, captured);
    }
    if (audio == nullptr)
    {
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    auto peaks = SnippetLibrary::computePeaks (*audio, 256);
    auto dryAudio = extractCapturedDry (captured);
    takeRecorder.addTake (std::move (audio), captured, std::move (peaks), std::move (dryAudio));

    // Stems were captured in lockstep with the take, so they share its length.
    if (stemCapture.getSource() == "take")
        finaliseStems (captured);

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::saveTake (int id)
{
    // Selecting the target without notifying: savePendingTake notifies.
    if (id > 0 && id != takeRecorder.getSelectedTakeId())
        takeRecorder.selectTake (id);
    savePendingTake();
}

void BluePrinterAudioProcessor::discardTake (int id)
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture())
        return;
    const int takeId = id > 0 ? id : takeRecorder.getSelectedTakeId();
    takeRecorder.deleteTake (takeId);
    invalidateTakeMelody (takeId);
    if (stemCapture.getSource() == "take")
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::selectTake (int id)
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture())
        return;
    if (id != takeRecorder.getSelectedTakeId() && stemCapture.getSource() == "take")
        stemCapture.clear();
    takeRecorder.selectTake (id);
    refreshMelodyPlayer();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::discardAllTakes()
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture())
        return;
    takeRecorder.clearTakes();
    takeMelodies.clear();
    ++takeMelodyGeneration;
    melodyAnalysingTakeId.store (-1);
    melodyAnalysing.store (false);
    refreshMelodyPlayer();
    if (stemCapture.getSource() == "take")
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setTakePlayback (bool enabled, int64_t startSample)
{
    if (enabled)
        stopSongPlayback();
    if (enabled)
    {
        if (! takeRecorder.canStartReview() || looper.isActive() || looper.isOverdubCapture()
            || songCapture.isActive() || songCapture.getWritePos() > 0)
            return;

        // Take review takes over the transport: the song rehearsal stops (0066).
        clearPracticeRunning();

        // One reviewer at a time: stop snippet playback and the looper
        // so the take review is the only thing playing.
        stopPlayback();
        if (looper.isPlaying())
            setLooperPlaying (false);

        stopMelodyPlayback();
        if (takeRecorder.isReviewPlaying())
            takeRecorder.seekReview (startSample < 0 ? takeRecorder.getTrimStart() : startSample);
        else
            takeRecorder.startReview (startSample);
    }
    else
    {
        takeRecorder.stopReview();
    }

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setTakePlaybackPosition (int64_t position)
{
    if (looper.isActive() || looper.isOverdubCapture())
        return;
    takeRecorder.seekReview (position);
}

void BluePrinterAudioProcessor::setTakeTrim (int64_t startSample, int64_t endSample)
{
    if (looper.isActive() || looper.isOverdubCapture())
        return;
    if (takeRecorder.setTrim (startSample, endSample))
    {
        stopMelodyPlayback();
        listeners.call ([](Listener& l) { l.transportChanged(); });
    }
}

void BluePrinterAudioProcessor::undoTakeOverdub()
{
    if (looper.isActive() || looper.isOverdubCapture() || looper.isPlaying()
        || playbackActive.load (std::memory_order_acquire) || melodyPlayer.isPlaying())
        return;
    if (! takeRecorder.undoOverdub())
        return;
    invalidateTakeMelody (takeRecorder.getSelectedTakeId());
    if (stemCapture.getSource() == "take")
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setTakeOverdub (bool enabled)
{
    takeRecorder.setOverdub (enabled);

    // Turning Dub on while a capture is already in flight only affects
    // the next capture; don't disturb the running one.
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::analyzeTakeMelody (int)
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture())
        return;

    const int takeId = takeRecorder.getSelectedTakeId();
    if (takeId <= 0)
        return;

    // Strong ref so the worker can read the take's audio even if the take is
    // deleted while the analysis runs. Prefer the clean companion dry (DI)
    // when available so distortion/reverb don't degrade YIN pitch tracking.
    auto audio = takeRecorder.getSelectedTakeDryAudio();
    if (audio == nullptr || audio->getNumSamples() <= 0)
        audio = takeRecorder.getSelectedTakeAudio();
    if (audio == nullptr || audio->getNumSamples() <= 0)
        return;

    stopMelodyPlayback();
    melodyAnalysing.store (true, std::memory_order_release);
    melodyAnalysingTakeId.store (takeId, std::memory_order_release);
    const auto generation = ++takeMelodyGeneration;
    listeners.call ([](Listener& l) { l.transportChanged(); });

    // The analysis walks the whole take (YIN per frame), so run it on a
    // worker and post the result back, mirroring detectSnippetKeyAndNotes.
    const double sr = getSampleRate();
    const auto alive = aliveToken;
    std::thread ([this, takeId, audio, sr, generation, alive]()
    {
        MelodyAnalyzer::Result result;
        BluePrinterAudioProcessor::setCrashOp ("analyzing take melody (MelodyAnalyzer)");
        try
        {
            result = MelodyAnalyzer::analyze (*audio, sr);
        }
        catch (...)
        {
            // Never leave the UI spinning: post an empty result instead.
            result = {};
        }
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");

        juce::MessageManager::callAsync ([this, takeId, generation, result, alive]()
        {
            if (! alive->load (std::memory_order_acquire))
                return;

            // A newer analysis (or a different take) superseded this one.
            if (generation != takeMelodyGeneration
                || melodyAnalysingTakeId.load (std::memory_order_acquire) != takeId)
                return;

            takeMelodies[takeId] = result;
            melodyAnalysing.store (false, std::memory_order_release);
            melodyAnalysingTakeId.store (-1, std::memory_order_release);
            refreshMelodyPlayer();
            listeners.call ([](Listener& l) { l.transportChanged(); });
        });
    }).detach();
}

void BluePrinterAudioProcessor::setMelodyPlayback (bool enabled, int64_t startSample)
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture()
        || songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    if (enabled)
    {
        stopSongPlayback();
        const int selected = takeRecorder.getSelectedTakeId();
        const auto it = takeMelodies.find (selected);
        if (it == takeMelodies.end() || it->second.notes.empty())
            return;

        // Melody audition takes over the transport: the song rehearsal stops
        // (0066).
        clearPracticeRunning();

        // One player at a time: stop snippet playback, the looper and take
        // review so the melody audition is the only thing sounding.
        stopPlayback();
        if (looper.isPlaying())
            setLooperPlaying (false);
        if (takeRecorder.isReviewPlaying())
            takeRecorder.stopReview();

        melodyPlayer.setNotes (it->second.notes);
        // A start offset auditions from a chosen note; -1 plays from the top.
        melodyPlayer.start (startSample);
        melodySource   = MelodySource::take;
        melodySourceId = selected;
    }
    else
    {
        stopMelodyPlayback();
    }

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::setSnippetMelodyPlayback (int id, bool enabled, int64_t startSample)
{
    if (takeRecorder.isActive() || takeRecorder.isOverdubCapture()
        || songCapture.isActive() || songCapture.getWritePos() > 0)
        return;

    if (enabled)
    {
        stopSongPlayback();
        // Copy the notes out under the library lock, then hand them to the
        // player (message thread only, so no audio-thread hazard).
        MelodyPlayer::Notes notes;
        {
            auto snippet = library.findById (id);
            if (snippet == nullptr || snippet->melody.empty())
                return;

            notes.reserve (snippet->melody.size());
            for (const auto& n : snippet->melody)
                notes.push_back ({ n.startSample, n.lengthSamples, n.midi, n.cents, 1.0f });
        }

        // Melody audition takes over the transport: the song rehearsal stops
        // (0066).
        clearPracticeRunning();

        // One player at a time, exactly like the take audition.
        stopPlayback();
        if (looper.isPlaying())
            setLooperPlaying (false);
        if (takeRecorder.isReviewPlaying())
            takeRecorder.stopReview();

        melodyPlayer.setNotes (std::move (notes));
        melodyPlayer.start (startSample);
        melodySource   = MelodySource::snippet;
        melodySourceId = id;
    }
    else
    {
        stopMelodyPlayback();
    }

    listeners.call ([](Listener& l) { l.transportChanged(); });
}

void BluePrinterAudioProcessor::stopMelodyPlayback()
{
    melodyPlayer.stop();
    // Playback has ended: release the retained previous note list now rather
    // than leaving it for the next setNotes() (the audio thread keeps its own
    // strong reference, so this is safe mid-render).
    melodyPlayer.collectRetired();
    melodySource   = MelodySource::none;
    melodySourceId = -1;
}

juce::String BluePrinterAudioProcessor::getMelodyPlayingSource() const
{
    if (! melodyPlayer.isPlaying())
        return {};
    switch (melodySource)
    {
        case MelodySource::take:    return "take";
        case MelodySource::snippet: return "snippet";
        case MelodySource::none:    break;
    }
    return {};
}

int BluePrinterAudioProcessor::getMelodyPlayingId() const
{
    return melodyPlayer.isPlaying() ? melodySourceId : -1;
}

bool BluePrinterAudioProcessor::isSnippetMelodyAnalysing (int id) const
{
    return snippetMelodyAnalysing.find (id) != snippetMelodyAnalysing.end();
}

const MelodyAnalyzer::Result* BluePrinterAudioProcessor::getTakeMelody (int id) const
{
    const auto it = takeMelodies.find (id);
    return it != takeMelodies.end() ? &it->second : nullptr;
}

void BluePrinterAudioProcessor::analyzeSnippetMelody (int id)
{
    // Hold a strong ref to the snippet's audio so the worker can analyse it
    // even if the snippet is deleted meanwhile (mirrors detectSnippetKeyAndNotes).
    std::shared_ptr<const juce::AudioBuffer<float>> audio;
    double sampleRate = 0.0;
    {
        auto snippet = library.findById (id);
        if (snippet == nullptr || snippet->audio == nullptr
            || snippet->audio->getNumSamples() <= 0)
            return;
        audio = snippet->audio;
        sampleRate = snippet->sampleRate;
        if (snippet->hasDry())
        {
            double dryRate = sampleRate;
            juce::String dryErr;
            if (auto dryBuf = SnippetLibrary::loadDryAudio (*snippet, &dryRate, dryErr))
            {
                audio = std::move (dryBuf);
                sampleRate = dryRate;
            }
        }
    }

    // A fresh request supersedes any in-flight analysis of the same snippet,
    // so a slow worker can't clobber a newer result.
    const int generation = ++snippetMelodyGeneration;
    snippetMelodyGenerations[id] = generation;
    snippetMelodyAnalysing.insert (id);

    // Stop auditioning this snippet's old melody while it is re-analysed.
    if (melodySource == MelodySource::snippet && melodySourceId == id)
        stopMelodyPlayback();

    listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });

    const auto alive = aliveToken;
    std::thread ([this, id, generation, audio, sampleRate, alive]()
    {
        MelodyAnalyzer::Result result;
        BluePrinterAudioProcessor::setCrashOp ("analyzing snippet melody (MelodyAnalyzer)");
        try
        {
            result = MelodyAnalyzer::analyze (*audio, sampleRate);
        }
        catch (...)
        {
            result = {};
        }
        BluePrinterAudioProcessor::setCrashOp ("no chain operation in progress");

        juce::MessageManager::callAsync ([this, id, generation, result, alive]()
        {
            if (! alive->load (std::memory_order_acquire))
                return;

            // Superseded by a newer request (or the snippet was deleted).
            const auto genIt = snippetMelodyGenerations.find (id);
            if (genIt == snippetMelodyGenerations.end()
                || genIt->second != generation)
                return;

            snippetMelodyGenerations.erase (genIt);
            snippetMelodyAnalysing.erase (id);

            auto snippet = library.findById (id);
            if (snippet != nullptr)
            {
                std::vector<Snippet::MelodyNote> notes;
                notes.reserve (result.notes.size());
                for (const auto& n : result.notes)
                    notes.push_back ({ n.startSample, n.lengthSamples, n.midi, n.cents });
                if (library.updateMelody (id, std::move (notes)))
                {
                    // The analyser also names the key; fill it in when the
                    // snippet has never had key detection run on it.
                    if (snippet->key.isEmpty() && result.key.isNotEmpty())
                    {
                        snippet->key           = result.key;
                        snippet->keyConfidence = result.keyConfidence;
                        snippet->detectedNotes = result.detectedNotes;
                    }

                    if (! library.persistMetadata (id))
                    {
                        juce::ScopedLock lock (libraryFolderLock);
                        lastSaveError = "Melody analysis result could not be saved to disk. "
                                        "Make sure a library folder is set and the file is writable.";
                    }
                }
            }

            listeners.call ([](Listener& l) { l.libraryChanged(); l.transportChanged(); });
        });
    }).detach();
}

void BluePrinterAudioProcessor::invalidateTakeMelody (int id)
{
    takeMelodies.erase (id);
    if (melodyAnalysingTakeId.load (std::memory_order_acquire) == id)
    {
        ++takeMelodyGeneration;
        melodyAnalysingTakeId.store (-1, std::memory_order_release);
        melodyAnalysing.store (false, std::memory_order_release);
    }
    refreshMelodyPlayer();
}

void BluePrinterAudioProcessor::refreshMelodyPlayer()
{
    // Reload the player for the newly selected take and stop any audition
    // that belonged to the previous one (including a library snippet's).
    stopMelodyPlayback();
    const int selected = takeRecorder.getSelectedTakeId();
    const auto it = takeMelodies.find (selected);
    if (it != takeMelodies.end())
        melodyPlayer.setNotes (it->second.notes);
    else
        melodyPlayer.clearNotes();
}

void BluePrinterAudioProcessor::savePendingTake()
{
    if (! takeRecorder.hasSelectedTake())
        return;

    // Don't save mid-capture (the Enter shortcut can fire through an overdub).
    if (takeRecorder.isActive()
        || takeRecorder.isOverdubCapture())
        return;

    const auto id = takeRecorder.getSelectedTakeId();
    auto audio = takeRecorder.getSelectedTrimmedAudio();
    auto dryAudio = takeRecorder.getSelectedTrimmedDryAudio();
    if (audio == nullptr || audio->getNumSamples() <= 0)
    {
        takeRecorder.deleteTake (id);
        if (stemCapture.getSource() == "take")
            stemCapture.clear();
        listeners.call ([](Listener& l) { l.transportChanged(); });
        return;
    }

    takeRecorder.stopReview();

    // The take owns its audio (a private buffer), so no record lock is needed.
    auto defaultName = "Snippet " + juce::Time::getCurrentTime().formatted ("%Y-%m-%d %H:%M:%S");
    auto snippet = library.addSnippet (audio, getSampleRate(), defaultName);
    if (snippet != nullptr && dryAudio != nullptr)
        library.setSnippetDryAudio (snippet->id, std::move (dryAudio));

    // Attach the analysed melody (0054), if any, and drop the session cache:
    // the melody now lives with the library item (and its sidecar).
    stopMelodyPlayback();
    if (snippet != nullptr)
    {
        const auto melodyIt = takeMelodies.find (id);
        if (melodyIt != takeMelodies.end() && ! melodyIt->second.notes.empty())
        {
            std::vector<Snippet::MelodyNote> notes;
            notes.reserve (melodyIt->second.notes.size());
            for (const auto& n : melodyIt->second.notes)
            {
                const auto start = juce::jmax (n.startSample, takeRecorder.getTrimStart());
                const auto end = juce::jmin (n.startSample + n.lengthSamples, takeRecorder.getTrimEnd());
                if (end > start)
                    notes.push_back ({ start - takeRecorder.getTrimStart(), end - start, n.midi, n.cents });
            }
            snippet->melody = std::move (notes);
        }
    }
    invalidateTakeMelody (id);

    // The saved take leaves the stack — it is a library snippet now.
    takeRecorder.deleteTake (id);
    if (stemCapture.getSource() == "take")
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });

    if (snippet != nullptr)
    {
        juce::File folder;
        {
            juce::ScopedLock lock (libraryFolderLock);
            folder = libraryFolder;
        }
        if (folder.isDirectory())
        {
            juce::String outPath, outDryPath, outError;
            if (library.saveSnippetToFolder (*snippet, folder, outPath, outError, &outDryPath))
            {
                library.markSaved (snippet->id, outPath);
                if (outDryPath.isNotEmpty())
                    library.markDrySaved (snippet->id, outDryPath);
            }
            else
            {
                juce::ScopedLock lock (libraryFolderLock);
                lastSaveError = outError;
            }
        }
    }
    listeners.call ([](Listener& l) { l.libraryChanged(); });
}

void BluePrinterAudioProcessor::discardPendingTake()
{
    if (! takeRecorder.hasSelectedTake())
        return;

    // Don't discard mid-capture (the Enter shortcut can fire through an overdub).
    if (takeRecorder.isRecordingRequested()
        || takeRecorder.isOverdubCapture())
        return;

    takeRecorder.deleteTake (takeRecorder.getSelectedTakeId());
    if (stemCapture.getSource() == "take")
        stemCapture.clear();
    listeners.call ([](Listener& l) { l.transportChanged(); });
}

//==============================================================================
juce::AudioProcessorEditor* BluePrinterAudioProcessor::createEditor()
{
    auto webViewOptions = juce::WebBrowserComponent::Options{};

   #if JUCE_WINDOWS
    // Always pass a writable userDataFolder to areOptionsSupported(): when
    // installed under C:\Program Files\BluePrinter\, an empty userDataFolder
    // causes WebView2 to try creating BluePrinter.exe.WebView2 beside the exe,
    // which fails with E_ACCESSDENIED and falsely triggers the fallback editor.
    auto userDataFolder = juce::File::getSpecialLocation (juce::File::windowsLocalAppData)
                              .getChildFile ("Retrokielto")
                              .getChildFile ("BluePrinter")
                              .getChildFile ("WebView2Cache");
    userDataFolder.createDirectory();
    webViewOptions = webViewOptions
        .withBackend (juce::WebBrowserComponent::Options::Backend::webview2)
        .withWinWebView2Options (juce::WebBrowserComponent::Options::WinWebView2{}
                                     .withUserDataFolder (userDataFolder)
                                     .withAdditionalBrowserArguments (
                                         juce::String::fromUTF8 ("--allow-no-sandbox-job --disable-gpu")));
   #endif
    // macOS (WKWebView) and Linux (WebKitGTK) use JUCE's default backend; if
    // that is unavailable, fall back to the native editor.

    if (! juce::WebBrowserComponent::areOptionsSupported (webViewOptions))
        return new BluePrinterAudioProcessorEditor (*this);

    return new BluePrinterWebViewEditor (*this);
}

bool BluePrinterAudioProcessor::hasEditor() const
{
    return true;
}

//==============================================================================
void BluePrinterAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    // Stash the non-automatable metronome settings in the same ValueTree
    // so they survive a project save/load.
    state.setProperty ("metronomeEnabled", metronomeEnabled.load(), nullptr);
    state.setProperty ("bpm",              bpm.load(),              nullptr);
    state.setProperty ("countInBeats",     countInBeats.load(),     nullptr);
    state.setProperty ("looperLengthBars", looper.getLengthBars(), nullptr);
    state.setProperty ("timeSignatureNumerator",   timeSignatureNumerator.load(),   nullptr);
    state.setProperty ("timeSignatureDenominator", timeSignatureDenominator.load(), nullptr);
    state.setProperty ("tunerReferencePitch",      tunerReferencePitch.load(),      nullptr);
    state.setProperty ("tunerOpen",                tunerOpen.load(),                nullptr);
    state.setProperty ("loopLevel",        loopLevel.load(),        nullptr);
    state.setProperty ("dryLevel",         dryLevel.load(),         nullptr);
    state.setProperty ("saveDryEnabled",   saveDryEnabled.load(),   nullptr);
    state.setProperty ("overdubLevel",     overdubLevel.load(),     nullptr);
    // Monitor/output soft-clip guard (0048).
    state.setProperty ("clipGuardEnabled",   clipGuardEnabled.load(),   nullptr);
    state.setProperty ("clipGuardCeilingDb", clipGuardCeilingDb.load(), nullptr);
    state.setProperty ("midiClockEnabled", midiClockEnabled.load(), nullptr);
    state.setProperty ("midiClockOnRecord", midiClockOnRecord.load(), nullptr);
    state.setProperty ("clickDuringCapture", clickDuringCapture.load(), nullptr);
    state.setProperty ("midiDeviceName",   midiClockOutput.getDeviceName(),    nullptr);
    // Click sound tuning.
    state.setProperty ("clickLevel",        clickLevel.load(), nullptr);
    state.setProperty ("clickOutputOffset", clickOutputChannelOffset.load(), nullptr);
    state.setProperty ("clickPitch",        clickPitch,        nullptr);
    state.setProperty ("clickAccentPitch",  clickAccentPitch,  nullptr);
    state.setProperty ("clickDecay",        clickDecay,        nullptr);
    state.setProperty ("clickVolume",       clickVolume,       nullptr);
    state.setProperty ("clickAccentVolume", clickAccentVolume, nullptr);
    state.setProperty ("clickNoise",        clickNoise,        nullptr);
    // Click rhythm (0050).
    state.setProperty ("clickSubdivision",  clickSubdivision.load(), nullptr);
    state.setProperty ("clickAccentMask",   static_cast<int> (clickAccentMask.load()), nullptr);
    // VST3 chains: per-slot path + bypass + base64 plugin state for
    // both the MIDI and the audio chain, plus the folder-wide
    // blocklist and cached scan result. Stored as a JSON string so
    // ValueTree can carry an arbitrary blob.
    // SKIPPED while the deferred restore is still loading: the
    // standalone writes this blob to its settings file on every exit,
    // so quitting mid-restore would save the partial (empty) chain
    // bundle, and the next launch would restore that instead of the
    // last good state. Omitting the property makes the next launch
    // fall back to the properties file, which still holds the good
    // chains. The same applies for the whole self-heal launch
    // (stateRestoreSkippedThisLaunch): blobs were skipped and/or a
    // crashed plugin quarantined, so the in-memory chains hold DEFAULT
    // plugin states — capturing them at exit would overwrite the good
    // on-disk states (the "plugin state lost on close" wipe). The first
    // real user mutation (persistPluginChain) clears the flag, at which
    // point the defaults are user-accepted and capture resumes.
    if (! isChainRestoreInProgress()
        && ! stateRestoreSkippedThisLaunch.load (std::memory_order_relaxed))
        state.setProperty ("pluginChains", juce::JSON::toString (chainStatePersistence->makeState(), true), nullptr);
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void BluePrinterAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    std::unique_ptr<juce::XmlElement> xmlState (getXmlFromBinary (data, sizeInBytes));

    if (xmlState.get() != nullptr)
    {
        if (xmlState->hasTagName (apvts.state.getType()))
        {
            auto state = juce::ValueTree::fromXml (*xmlState);
            apvts.replaceState (state);

            metronomeEnabled.store (static_cast<bool>  (state.getProperty ("metronomeEnabled", true)));
            bpm.store              (static_cast<float> (state.getProperty ("bpm",              120.0f)));
            countInBeats.store     (static_cast<int>   (state.getProperty ("countInBeats",     4)));
            looper.setLengthBarsValue (static_cast<int> (state.getProperty ("looperLengthBars", 0)));
            timeSignatureNumerator.store (static_cast<int> (state.getProperty ("timeSignatureNumerator", 4)),
                                          std::memory_order_release);
            timeSignatureDenominator.store (static_cast<int> (state.getProperty ("timeSignatureDenominator", 4)),
                                            std::memory_order_release);
            tunerReferencePitch.store (static_cast<float> (state.getProperty ("tunerReferencePitch", 440.0f)),
                                       std::memory_order_release);
            setTunerOpen (static_cast<bool> (state.getProperty ("tunerOpen", false)));
            loopLevel.store        (static_cast<float> (state.getProperty ("loopLevel",        0.0f)));
            dryLevel.store         (static_cast<float> (state.getProperty ("dryLevel",         0.0f)));
            saveDryEnabled.store   (static_cast<bool>  (state.getProperty ("saveDryEnabled",   false)),
                                    std::memory_order_release);
            overdubLevel.store     (static_cast<float> (state.getProperty ("overdubLevel",     0.0f)));
            {
                // Monitor/output soft-clip guard (0048): additive properties,
                // defaults match the constructor (off, -1 dBFS) and the
                // ceiling is clamped to the supported -12..0 range.
                const bool  guardOn   = static_cast<bool>  (state.getProperty ("clipGuardEnabled",   false));
                const float guardCeil = static_cast<float> (state.getProperty ("clipGuardCeilingDb", -1.0f));
                clipGuardEnabled.store (guardOn, std::memory_order_release);
                clipGuardCeilingDb.store (std::isfinite (guardCeil)
                                              ? juce::jlimit (-12.0f, 0.0f, guardCeil) : -1.0f,
                                          std::memory_order_release);
            }
            midiClockEnabled.store (static_cast<bool>  (state.getProperty ("midiClockEnabled", false)));
            midiClockOnRecord.store (static_cast<bool> (state.getProperty ("midiClockOnRecord", false)));
            // Header-level click-during-capture gate. Old builds had
            // separate take/looper toggles; migrate by keeping the old
            // behaviour (on unless BOTH old toggles were off).
            clickDuringCapture.store (static_cast<bool> (state.getProperty (
                "clickDuringCapture",
                static_cast<bool> (state.getProperty ("clickDuringTake", true))
                    || static_cast<bool> (state.getProperty ("looperClickDuringCapture", true)))));
            midiClockOutput.setDeviceName (state.getProperty ("midiDeviceName", juce::String()).toString(), false);

            // Click sound tuning (defaults match resynthesizeClicks).
            const float savedClickLevel = static_cast<float> (state.getProperty ("clickLevel", 0.0f));
            clickLevel.store (std::isfinite (savedClickLevel)
                                  ? juce::jlimit (-60.0f, 10.0f, savedClickLevel) : 0.0f,
                              std::memory_order_release);
            clickOutputChannelOffset.store (
                juce::jlimit (0, 30, static_cast<int> (state.getProperty ("clickOutputOffset", 0))),
                std::memory_order_release);
            clickPitch        = static_cast<float> (state.getProperty ("clickPitch",        1000.0f));
            clickAccentPitch  = static_cast<float> (state.getProperty ("clickAccentPitch",  1500.0f));
            clickDecay        = static_cast<float> (state.getProperty ("clickDecay",         90.0f));
            clickVolume       = static_cast<float> (state.getProperty ("clickVolume",         0.35f));
            clickAccentVolume = static_cast<float> (state.getProperty ("clickAccentVolume",   0.50f));
            clickNoise        = static_cast<float> (state.getProperty ("clickNoise",          0.10f));
            {
                clickSubdivision.store (MetronomePlayer::normaliseSubdivision (
                    static_cast<int> (state.getProperty ("clickSubdivision", 0))),
                    std::memory_order_release);

                const int beats = juce::jmax (1, timeSignatureNumerator.load (std::memory_order_acquire));
                clickAccentMask.store (MetronomePlayer::fitAccentMaskToBeats (
                    static_cast<uint16_t> (static_cast<int> (state.getProperty ("clickAccentMask", 1))), beats),
                    std::memory_order_release);
            }
            resynthesizeClicks();

            // Read either the new "pluginChains" key or the pre-split
            // "pluginChain" key. The old key is the single-chain
            // format that applyChainState maps onto the audio chain.
            const auto chainJson = state.getProperty ("pluginChains").toString().isNotEmpty()
                ? state.getProperty ("pluginChains").toString()
                : state.getProperty ("pluginChain").toString();
            if (chainJson.isNotEmpty())
            {
                const auto chainVar = juce::JSON::parse (chainJson);
                juce::String error;
                applyChainState (chainVar, error);
                if (error.isNotEmpty())
                {
                    // Stash for the UI to display when it opens.
                    lastChainRestoreError = error;
                }
        }

        // If MIDI clock was enabled in a previous session, re-open the
        // output device so external gear picks up right away. Skipped in
        // "on record" mode: there the clock starts when a capture starts
        // (updateClockRunState opens the device then), not at launch.
        // This is deferred to the message thread because
        // MidiOutput::openDevice must run there.
        if (midiClockEnabled.load (std::memory_order_acquire)
            && ! midiClockOnRecord.load (std::memory_order_acquire))
        {
            juce::MessageManager::callAsync ([this]
            {
                if (! midiClockOutput.isOpen())
                    midiClockOutput.open();
            });
        }
    }
    }
}

juce::AudioProcessorValueTreeState::ParameterLayout BluePrinterAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    // Input trim (record level) in dB.
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        "Gain",
        "Input",
        juce::NormalisableRange<float> (-12.0f, 24.0f, 0.5f),
        0.0f));

    // Master monitor Output in dB. The ID is kept as "PlaybackVolume"
    // so saved sessions keep their value; it no longer scales only
    // playback — it is the final output gain.
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        "PlaybackVolume",
        "Output",
        juce::NormalisableRange<float> (-60.0f, 12.0f, 0.5f),
        0.0f));

    return layout;
}

//==============================================================================
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new BluePrinterAudioProcessor();
}

//==============================================================================
// User-state persistence (standalone-only — DAW hosts persist their own
// state via getStateInformation/setStateInformation and we leave that
// path alone).
//
// File (resolved by PropertiesFile::Options::getDefaultFile):
//   Windows: %APPDATA%\Retrokielto\BluePrinter.properties
//   macOS:   ~/Library/Application Support/Retrokielto/BluePrinter.properties
//   Linux:   ~/.config/Retrokielto/BluePrinter.properties
//
// Failure mode: any disk error (read-only volume, missing perms) leaves
// userState == nullptr and every save/restore call becomes a no-op. The
// app still runs in-memory; only the remember-across-launches behaviour
// degrades.

juce::PropertiesFile* BluePrinterAudioProcessor::getUserState()
{
    if (userState == nullptr)
    {
        juce::PropertiesFile::Options opts;
        opts.applicationName     = "BluePrinter";
        opts.filenameSuffix      = ".properties";
        opts.folderName          = "Retrokielto";
        // Required on Mac — without it JUCE 8 asserts. "Application
        // Support" is the Apple-recommended location.
        opts.osxLibrarySubFolder = "Application Support";
        opts.commonToAllUsers    = false;
        // XML is the only StorageFormat option in JUCE 8 (INI was
        // removed). The file is tiny so format doesn't matter.
        opts.storageFormat       = juce::PropertiesFile::storeAsXML;
        // Default is "save a few seconds after a change", which means a
        // crash mid-session can lose the last mutation. Force synchronous
        // writes so each setValue hits disk before we return.
        opts.millisecondsBeforeSaving = 0;
        userState = std::make_unique<juce::PropertiesFile> (opts);

        // The default file lives under the per-platform app-data dir;
        // PropertiesFile doesn't auto-create the parent directory, so
        // make sure it exists before the first save.
        if (auto* p = userState.get())
            p->getFile().getParentDirectory().createDirectory();
    }
    return userState.get();
}

void BluePrinterAudioProcessor::restoreUserState()
{
    auto* props = getUserState();
    if (props == nullptr)
        return;

    // Freshness anchor for the crash diagnostics (readFreshCrashOpDetail):
    // the properties file's mtime before this session writes anything.
    // The app is the only writer of both files, so a crash-info.txt
    // newer than this was written by the launch that just crashed.
    userStateMtimeAtLaunch = props->getFile().getLastModificationTime();

    // 1. Library folder. Setting it auto-loads any .wav sidecars.
    saveDryEnabled.store (props->getBoolValue ("saveDryEnabled", false), std::memory_order_release);
    clickOutputChannelOffset.store (
        juce::jlimit (0, 30, props->getIntValue ("clickOutputOffset", 0)),
        std::memory_order_release);
    {
        const auto midiJson = props->getValue ("liveMidiBindings");
        if (midiJson.isNotEmpty())
            midiControllerMap.fromJson (midiJson);
        const auto boardJson = props->getValue ("liveSessionBoard");
        if (boardJson.isNotEmpty())
        {
            const auto parsed = juce::JSON::parse (boardJson);
            if (auto* obj = parsed.getDynamicObject())
            {
                activeRigId = obj->getProperty ("activeRigId").toString();
                activeRigName = obj->getProperty ("activeRigName").toString();
                liveScenes.clear();
                if (const auto* sArr = obj->getProperty ("scenes").getArray())
                    for (const auto& sv : *sArr)
                        liveScenes.push_back (LiveRigStore::sceneFromVar (sv));
                liveStompboxes.clear();
                if (const auto* stArr = obj->getProperty ("stompboxes").getArray())
                    for (const auto& stv : *stArr)
                        liveStompboxes.push_back (LiveRigStore::stompboxFromVar (stv));
            }
        }
    }
    const auto folderPath = props->getValue ("libraryFolder");
    if (folderPath.isNotEmpty())
    {
        juce::File folder (folderPath);
        if (folder.isDirectory())
        {
            // setLibraryFolder also calls persistLibraryFolder(), which
            // is a no-op write here (we just read the same value back).
            setLibraryFolder (folder);
        }
        else
        {
            // The folder was moved or deleted since the last run. Keep
            // the stale path in the file so the user can see what they
            // had, but don't try to load it.
            {
                juce::ScopedLock lock (libraryFolderLock);
                libraryFolder = folder;
            }
        }
    }

    // 2. User tag names for the snippet colours. Stored as a JSON
    //    object keyed by colour key; empty names are dropped.
    const auto tagsJson = props->getValue ("tagNames");
    if (tagsJson.isNotEmpty())
    {
        const auto tagsVar = juce::JSON::parse (tagsJson);
        if (auto* tagsObj = tagsVar.getDynamicObject())
        {
            for (const auto& entry : tagsObj->getProperties())
                if (entry.value.isString() && entry.value.toString().trim().isNotEmpty())
                    tagNames[entry.name.toString()] = entry.value.toString().trim();
        }
    }

    // 3. Named setlists (0035). JSON array of { id, name, ids }. Loaded
    //    after the folder so we can drop entries whose snippet no longer
    //    exists (file removed or moved since the last run).
    const auto setlistsJson = props->getValue ("setlists");
    if (setlistsJson.isNotEmpty())
        setlists.fromJson (setlistsJson);
    {
        std::vector<int> validIds;
        for (const auto& snippet : library.snapshot())
            validIds.push_back (snippet->id);
        if (setlists.prune (validIds))
            armSetlistPersist();
    }

    // 4. Songs (0065). JSON array of planning documents; loaded after the
    //    folder for the same reason, then every link to a missing snippet is
    //    cleared (and persisted).
    const auto songsJson = props->getValue ("songs");
    if (songsJson.isNotEmpty())
        songs.fromJson (songsJson);
    {
        std::vector<int> validIds;
        for (const auto& snippet : library.snapshot())
            validIds.push_back (snippet->id);
        if (songs.prune (validIds))
            armSongPersist();
    }

    // VST3 chain restoration is deliberately NOT done here: it must run
    // after the device is prepared and the UI is up to report a failing
    // plugin. restoreSavedPluginChains() (and the host's setStateInformation)
    // own that deferred restore.
}

void BluePrinterAudioProcessor::restoreSavedPluginChains()
{
    if (pluginChainsRestored)
        return;

    pluginChainsRestored = true;

    auto* props = getUserState();
    if (props == nullptr)
        return;

    const auto chainVar = ChainStatePersistence::loadSavedState (*props);
    if (! chainVar.isObject())
        return;

    persistingPluginChain.store (true, std::memory_order_release);
    juce::String error;
    applyChainState (chainVar, error);
    persistingPluginChain.store (false, std::memory_order_release);
    if (error.isNotEmpty())
        lastChainRestoreError = error;
}

void BluePrinterAudioProcessor::persistLibraryFolder()
{
    if (auto* props = getUserState())
    {
        juce::ScopedLock lock (libraryFolderLock);
        props->setValue ("libraryFolder", libraryFolder.getFullPathName());
        props->saveIfNeeded();
    }
}

bool BluePrinterAudioProcessor::isChainRestoreInProgress() const
{
    if (restoreActive)
        return true;
    if (pendingPluginLoads.load (std::memory_order_acquire) != 0)
        return true;
    // A state blob queued by the load callback but not yet applied
    // (applied on the next timer tick): while it waits, the in-memory
    // chains would serialize the plugin's defaults instead of its
    // saved state, so treat the restore as still running.
    if (pendingStateApply != nullptr)
        return true;
    const juce::ScopedLock sl (chainLock);
    for (const auto& chain : chains)
        if (chain->hasPendingSlots())
            return true;
    return false;
}

void BluePrinterAudioProcessor::persistPluginChain()
{
    // Safe to call from any thread: hosted plugins notify parameter
    // changes from their audio thread (PluginChain's
    // AudioProcessorListener forwards straight here), so this only
    // touches atomics. The expensive serialize + disk write happens on
    // the message thread in flushPendingChainPersist (via timerCallback).
    if (persistingPluginChain.load (std::memory_order_acquire))
        return; // restore in progress, don't echo back
    // A real mutation means the user has seen and accepted the current
    // chain state (which may hold default plugin states after a self-
    // heal launch); from here on the exit capture includes the chains
    // again (see stateRestoreSkippedThisLaunch / getStateInformation).
    stateRestoreSkippedThisLaunch.store (false, std::memory_order_relaxed);
    // Debounced: the actual save (serializing every plugin's state and
    // writing the file) happens once, 500 ms after the last mutation —
    // see flushPendingChainPersist and timerCallback. Arming is safe
    // even while the deferred restore is still loading: the flush
    // itself refuses to write until the restore has fully completed,
    // and keeps the arm pending so a mutation made mid-restore (e.g.
    // the user adds a plugin while the saved ones are still loading)
    // is persisted as soon as the restore finishes instead of being
    // silently dropped.
    chainPersistPending.store (true, std::memory_order_release);
    chainPersistDeadline.store (juce::Time::currentTimeMillis() + 500,
                                std::memory_order_release);
}

void BluePrinterAudioProcessor::flushPendingChainPersist()
{
    if (! chainPersistPending.load (std::memory_order_acquire))
        return;
    // While the deferred restore is still loading saved slots, the
    // in-memory chains are partial (or empty); writing now would
    // replace the good state on disk with the partial one. Keep the
    // arm pending instead of dropping it — the timer retries every
    // tick, so once the restore completes the pending save writes the
    // complete state (including any mid-restore user mutations).
    if (isChainRestoreInProgress())
        return;
    chainPersistPending.store (false, std::memory_order_release);
    if (auto* props = getUserState())
    {
        props->setValue ("pluginChains",
                         juce::JSON::toString (chainStatePersistence->makeState(), false));
        props->saveIfNeeded();
    }
}

//==============================================================================
// Stage Mode & Live Rigs (0070 / 0071)

bool BluePrinterAudioProcessor::isStompboxActive (const LiveStompbox& stomp) const
{
    auto* chain = getChainById (stomp.chainId);
    if (chain == nullptr)
        return false;
    if (stomp.target == "chainMute")
        return ! chain->isMuted();
    if (stomp.target == "slotBypass")
    {
        if (stomp.slotIndex < 0 || stomp.slotIndex >= chain->getNumPlugins())
            return false;
        return ! chain->isSlotBypassed (stomp.slotIndex);
    }
    // Default "chainInput": active when input is NOT muted (trails/spillover).
    return ! chain->isInputMuted();
}

juce::var BluePrinterAudioProcessor::getLiveStateSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("activeRigId", activeRigId);
    obj->setProperty ("activeRigName", activeRigName);
    obj->setProperty ("activeSceneIndex", activeSceneIndex);
    obj->setProperty ("activeSongIndex", activeLiveSongIndex);
    obj->setProperty ("midiLearnAction", midiControllerMap.getLearnAction());
    obj->setProperty ("midiBindings", midiControllerMap.toVar());

    juce::Array<juce::var> scenesArr;
    for (const auto& s : liveScenes)
        scenesArr.add (LiveRigStore::sceneToVar (s));
    obj->setProperty ("scenes", juce::var (scenesArr));

    juce::Array<juce::var> stompsArr;
    for (const auto& st : liveStompboxes)
    {
        auto v = LiveRigStore::stompboxToVar (st);
        if (auto* stObj = v.getDynamicObject())
            stObj->setProperty ("active", isStompboxActive (st));
        stompsArr.add (v);
    }
    obj->setProperty ("stompboxes", juce::var (stompsArr));

    juce::Array<juce::var> rigsArr;
    for (const auto& r : liveRigStore.listRigs())
    {
        auto* rObj = new juce::DynamicObject();
        rObj->setProperty ("id", r.id);
        rObj->setProperty ("name", r.name);
        rObj->setProperty ("sceneCount", r.sceneCount);
        rObj->setProperty ("stompboxCount", r.stompboxCount);
        rigsArr.add (juce::var (rObj));
    }
    obj->setProperty ("rigs", juce::var (rigsArr));

    // Compact chain summary for Stage Mode Edit pickers & live trails status.
    juce::Array<juce::var> chainsArr;
    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            auto* cObj = new juce::DynamicObject();
            cObj->setProperty ("id", ch->getChainId());
            cObj->setProperty ("name", ch->getName());
            cObj->setProperty ("inputMuted", ch->isInputMuted());
            cObj->setProperty ("muted", ch->isMuted());
            cObj->setProperty ("wantsMidi", ch->wantsMidiPass());
            cObj->setProperty ("volumeDb", static_cast<double> (ch->getVolumeDb()));
            juce::Array<juce::var> slotArr;
            const int numSlots = ch->getNumPlugins();
            for (int i = 0; i < numSlots; ++i)
            {
                auto* sObj = new juce::DynamicObject();
                sObj->setProperty ("name", ch->getSlotName (i));
                sObj->setProperty ("bypassed", ch->isSlotBypassed (i));
                slotArr.add (juce::var (sObj));
            }
            cObj->setProperty ("slots", juce::var (slotArr));
            chainsArr.add (juce::var (cObj));
        }
    }
    obj->setProperty ("chains", juce::var (chainsArr));

    return juce::var (obj);
}

bool BluePrinterAudioProcessor::selectLiveScene (int index)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;

    const auto& scene = liveScenes[static_cast<size_t> (index)];
    activeSceneIndex = index;

    for (const auto& ov : scene.chains)
    {
        auto* chain = getChainById (ov.chainId);
        if (chain == nullptr)
            continue;
        chain->setInputMuted (ov.inputMuted);
        chain->setMuted (ov.hardMuted);
        chain->setVolumeDb (ov.volumeDb);
        // setWantsMidi(false) automatically queues All-Notes-Off on disarm.
        chain->setWantsMidi (ov.wantsMidi);
        const int count = juce::jmin (chain->getNumPlugins(),
                                      static_cast<int> (ov.slotBypasses.size()));
        for (int i = 0; i < count; ++i)
        {
            const bool wantBypass = ov.slotBypasses[static_cast<size_t> (i)];
            if (chain->isSlotBypassed (i) != wantBypass)
                chain->setBypass (i, wantBypass);
        }
    }

    if (scene.bpm > 0.0f)
        setBpm (scene.bpm);

    // Send outbound Program Change to drum machine before Start so hardware
    // launches the new pattern on beat 1.
    if (scene.drumPcProgram >= 0)
    {
        if (! midiClockOutput.isOpen())
            midiClockOutput.open();
        midiClockOutput.sendProgramChange (scene.drumPcChannel, scene.drumPcProgram);
    }

    if (scene.clockAction == "start")
        setMidiClockEnabled (true);
    else if (scene.clockAction == "stop")
        setMidiClockEnabled (false);

    listeners.call ([](Listener& l)
    {
        l.pluginChainChanged();
        l.transportChanged();
        l.liveStateChanged();
    });
    return true;
}

bool BluePrinterAudioProcessor::captureLiveScene (int index, const juce::String& name,
                                                  float sceneBpm, const juce::String& clockAction,
                                                  int drumPcChannel, int drumPcProgram)
{
    if (index < 0 || index >= LiveRigDocument::maxScenes)
        return false;

    if (index >= static_cast<int> (liveScenes.size()))
        liveScenes.resize (static_cast<size_t> (index + 1));

    LiveScene scene;
    scene.name = name.trim().isNotEmpty() ? name.trim().substring (0, 40)
                                          : ("Scene " + juce::String (index + 1));
    scene.bpm = (sceneBpm > 0.0f) ? juce::jlimit (20.0f, 300.0f, sceneBpm) : 0.0f;
    scene.clockAction = (clockAction == "start" || clockAction == "stop")
        ? clockAction : juce::String ("keep");
    scene.drumPcChannel = juce::jlimit (1, 16, drumPcChannel);
    scene.drumPcProgram = (drumPcProgram >= 0) ? juce::jlimit (0, 127, drumPcProgram) : -1;

    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            LiveChainOverride ov;
            ov.chainId = ch->getChainId();
            ov.inputMuted = ch->isInputMuted();
            ov.hardMuted = ch->isMuted();
            ov.volumeDb = ch->getVolumeDb();
            ov.wantsMidi = ch->wantsMidiPass();
            const int numSlots = ch->getNumPlugins();
            for (int i = 0; i < numSlots; ++i)
                ov.slotBypasses.push_back (ch->isSlotBypassed (i));
            scene.chains.push_back (std::move (ov));
        }
    }

    liveScenes[static_cast<size_t> (index)] = std::move (scene);
    activeSceneIndex = index;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::updateLiveSceneMeta (int index, const juce::String& name,
                                                     float sceneBpm, const juce::String& clockAction,
                                                     int drumPcChannel, int drumPcProgram)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;

    auto& scene = liveScenes[static_cast<size_t> (index)];
    if (name.trim().isNotEmpty())
        scene.name = name.trim().substring (0, 40);
    scene.bpm = (sceneBpm > 0.0f) ? juce::jlimit (20.0f, 300.0f, sceneBpm) : 0.0f;
    scene.clockAction = (clockAction == "start" || clockAction == "stop")
        ? clockAction : juce::String ("keep");
    scene.drumPcChannel = juce::jlimit (1, 16, drumPcChannel);
    scene.drumPcProgram = (drumPcProgram >= 0) ? juce::jlimit (0, 127, drumPcProgram) : -1;

    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteLiveScene (int index)
{
    if (index < 0 || index >= static_cast<int> (liveScenes.size()))
        return false;
    liveScenes.erase (liveScenes.begin() + index);
    if (activeSceneIndex == index)
        activeSceneIndex = -1;
    else if (activeSceneIndex > index)
        --activeSceneIndex;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::toggleLiveStompbox (int index)
{
    if (index < 0 || index >= static_cast<int> (liveStompboxes.size()))
        return false;

    const auto& stomp = liveStompboxes[static_cast<size_t> (index)];
    auto* chain = getChainById (stomp.chainId);
    if (chain == nullptr)
        return false;

    if (stomp.target == "chainMute")
    {
        chain->setMuted (! chain->isMuted());
    }
    else if (stomp.target == "slotBypass")
    {
        if (stomp.slotIndex < 0 || stomp.slotIndex >= chain->getNumPlugins())
            return false;
        chain->setBypass (stomp.slotIndex, ! chain->isSlotBypassed (stomp.slotIndex));
    }
    else
    {
        chain->setInputMuted (! chain->isInputMuted());
    }

    listeners.call ([](Listener& l)
    {
        l.pluginChainChanged();
        l.liveStateChanged();
    });
    return true;
}

bool BluePrinterAudioProcessor::setLiveStompbox (int index, const juce::String& label,
                                                 const juce::String& target,
                                                 const juce::String& chainId, int slotIndex)
{
    if (index < 0 || index >= LiveRigDocument::maxStompboxes)
        return false;
    if (index >= static_cast<int> (liveStompboxes.size()))
        liveStompboxes.resize (static_cast<size_t> (index + 1));

    LiveStompbox st;
    st.label = label.trim().isNotEmpty() ? label.trim().substring (0, 32)
                                         : ("Stomp " + juce::String (index + 1));
    st.target = (target == "chainMute" || target == "slotBypass") ? target : juce::String ("chainInput");
    st.chainId = chainId.trim().substring (0, 32);
    st.slotIndex = juce::jmax (0, slotIndex);
    liveStompboxes[static_cast<size_t> (index)] = std::move (st);

    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::clearLiveStompbox (int index)
{
    if (index < 0 || index >= static_cast<int> (liveStompboxes.size()))
        return false;
    liveStompboxes.erase (liveStompboxes.begin() + index);
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::saveLiveRig (const juce::String& name, const juce::String& existingId,
                                             juce::String& outId, juce::String& outError)
{
    LiveRigDocument doc;
    doc.id = existingId;
    doc.name = name;
    doc.chainsState = chainStatePersistence->makeState();
    doc.scenes = liveScenes;
    doc.stompboxes = liveStompboxes;

    if (! liveRigStore.saveRig (doc, outId, outError))
        return false;

    activeRigId = outId;
    activeRigName = doc.name.trim().isNotEmpty() ? doc.name.trim() : outId;
    persistLiveSessionBoard();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::loadLiveRig (const juce::String& id, juce::String& outError)
{
    LiveRigDocument doc;
    if (! liveRigStore.loadRig (id, doc, outError))
        return false;

    if (! doc.chainsState.isVoid())
        applyChainState (doc.chainsState, outError);

    activeRigId = doc.id;
    activeRigName = doc.name;
    liveScenes = std::move (doc.scenes);
    liveStompboxes = std::move (doc.stompboxes);
    activeSceneIndex = liveScenes.empty() ? -1 : 0;
    persistLiveSessionBoard();

    if (activeSceneIndex == 0)
        selectLiveScene (0);
    else
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteLiveRig (const juce::String& id)
{
    const bool ok = liveRigStore.deleteRig (id);
    if (ok && activeRigId == id)
    {
        activeRigId.clear();
        activeRigName.clear();
        persistLiveSessionBoard();
    }
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
    return ok;
}

void BluePrinterAudioProcessor::startMidiLearn (const juce::String& action)
{
    midiControllerMap.startLearn (action);
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::cancelMidiLearn()
{
    midiControllerMap.cancelLearn();
    listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::clearMidiBinding (const juce::String& action)
{
    if (midiControllerMap.clearBinding (action))
    {
        persistLiveMidiBindings();
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
    }
}

void BluePrinterAudioProcessor::setActiveLiveSongIndex (int index)
{
    const auto& allSongs = songs.all();
    if (allSongs.empty() || index < 0 || index >= static_cast<int> (allSongs.size()))
    {
        activeLiveSongIndex = -1;
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
        return;
    }

    activeLiveSongIndex = index;
    const auto& song = allSongs[static_cast<size_t> (index)];
    setBpm (song.bpm);
    setTimeSignature (song.numerator, song.denominator);

    if (song.liveRigId.isNotEmpty() && song.liveRigId != activeRigId)
    {
        juce::String err;
        loadLiveRig (song.liveRigId, err);
    }
    if (song.defaultSceneIndex >= 0 && song.defaultSceneIndex < static_cast<int> (liveScenes.size()))
        selectLiveScene (song.defaultSceneIndex);
    else
        listeners.call ([](Listener& l) { l.liveStateChanged(); });
}

void BluePrinterAudioProcessor::navigateLive (const juce::String& target, int delta)
{
    if (delta == 0)
        return;

    if (target == "scene")
    {
        const int count = static_cast<int> (liveScenes.size());
        if (count <= 0)
            return;
        int next = activeSceneIndex < 0 ? 0 : (activeSceneIndex + delta) % count;
        if (next < 0)
            next += count;
        selectLiveScene (next);
    }
    else if (target == "song")
    {
        const int count = static_cast<int> (songs.all().size());
        if (count > 0)
        {
            int next = activeLiveSongIndex < 0 ? 0 : (activeLiveSongIndex + delta) % count;
            if (next < 0)
                next += count;
            setActiveLiveSongIndex (next);
            return;
        }
        // Fallback when no songs exist: step through saved Rigs.
        const auto rigs = liveRigStore.listRigs();
        if (rigs.empty())
            return;
        int cur = -1;
        for (size_t i = 0; i < rigs.size(); ++i)
            if (rigs[i].id == activeRigId)
                cur = static_cast<int> (i);
        int next = cur < 0 ? 0 : (cur + delta) % static_cast<int> (rigs.size());
        if (next < 0)
            next += static_cast<int> (rigs.size());
        juce::String err;
        loadLiveRig (rigs[static_cast<size_t> (next)].id, err);
    }
}

void BluePrinterAudioProcessor::handleLiveMidiAction (const juce::String& action)
{
    if (action == "scene:prev")
        navigateLive ("scene", -1);
    else if (action == "scene:next")
        navigateLive ("scene", 1);
    else if (action == "song:prev")
        navigateLive ("song", -1);
    else if (action == "song:next")
        navigateLive ("song", 1);
    else if (action.startsWith ("scene:"))
        selectLiveScene (action.fromFirstOccurrenceOf ("scene:", false, false).getIntValue());
    else if (action.startsWith ("stomp:"))
        toggleLiveStompbox (action.fromFirstOccurrenceOf ("stomp:", false, false).getIntValue());
    else if (action == "jam:clock")
        setJamRunning (! isJamRunning());
    else if (action.startsWith ("jam:pattern:"))
        jamQueuePattern (action.fromFirstOccurrenceOf ("jam:pattern:", false, false).getIntValue());
    else if (action.startsWith ("jam:loop:"))
        jamLoopRecord (action.fromFirstOccurrenceOf ("jam:loop:", false, false).getIntValue());
    else if (action.startsWith ("jam:loopMute:"))
    {
        const int idx = action.fromFirstOccurrenceOf ("jam:loopMute:", false, false).getIntValue();
        jamLoopSetMuted (idx, ! jamLooper.getLaneStatus (idx).muted);
    }
    else if (action.startsWith ("jam:chainMute:"))
    {
        const auto cid = action.fromFirstOccurrenceOf ("jam:chainMute:", false, false);
        if (auto* ch = getChainById (cid))
            setChainMute (cid, ! ch->isMuted());
    }
}

void BluePrinterAudioProcessor::persistLiveMidiBindings()
{
    if (auto* props = getUserState())
    {
        props->setValue ("liveMidiBindings", midiControllerMap.toJson());
        props->saveIfNeeded();
    }
}

void BluePrinterAudioProcessor::persistLiveSessionBoard()
{
    if (auto* props = getUserState())
    {
        auto* obj = new juce::DynamicObject();
        obj->setProperty ("activeRigId", activeRigId);
        obj->setProperty ("activeRigName", activeRigName);
        juce::Array<juce::var> sArr;
        for (const auto& s : liveScenes)
            sArr.add (LiveRigStore::sceneToVar (s));
        obj->setProperty ("scenes", juce::var (sArr));
        juce::Array<juce::var> stArr;
        for (const auto& st : liveStompboxes)
            stArr.add (LiveRigStore::stompboxToVar (st));
        obj->setProperty ("stompboxes", juce::var (stArr));
        props->setValue ("liveSessionBoard", juce::JSON::toString (juce::var (obj), false));
        props->saveIfNeeded();
    }
}

// =============================================================================
// Jam Mode (0073/0074)
// =============================================================================

juce::var BluePrinterAudioProcessor::getJamStateSnapshot() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty ("running", jamRunning.load (std::memory_order_acquire));
    obj->setProperty ("activePattern", stepSequencer.getActivePattern());
    obj->setProperty ("queuedPattern", stepSequencer.getQueuedPattern());
    obj->setProperty ("currentStep", stepSequencer.getCurrentStep());
    obj->setProperty ("recordArmedLane", stepSequencer.getRecordArmedLane());
    obj->setProperty ("activeSetId", activeJamSetId);
    obj->setProperty ("activeSetName", activeJamSetName);
    obj->setProperty ("sequencer", stepSequencer.toVar());
    obj->setProperty ("midiLearnAction", midiControllerMap.getLearnAction());
    obj->setProperty ("midiBindings", midiControllerMap.toVar());

    juce::Array<juce::var> loopsArr;
    const char* defaultLoopNames[MultiTrackLooper::maxLanes] = { "Bass", "Guitar", "Lead", "Texture" };
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
    {
        const auto st = jamLooper.getLaneStatus (i);
        auto* lObj = new juce::DynamicObject();
        lObj->setProperty ("index", i);
        lObj->setProperty ("name", defaultLoopNames[i]);
        lObj->setProperty ("state", static_cast<int> (st.state));
        lObj->setProperty ("lengthBars", st.lengthBars);
        lObj->setProperty ("lengthSamples", st.lengthSamples);
        lObj->setProperty ("muted", st.muted);
        lObj->setProperty ("queued", st.queuedAction);
        lObj->setProperty ("gainDb", static_cast<double> (st.gainDb));
        lObj->setProperty ("level", static_cast<double> (st.level));
        loopsArr.add (juce::var (lObj));
    }
    obj->setProperty ("loopLanes", juce::var (loopsArr));

    juce::Array<juce::var> setsArr;
    for (const auto& s : jamSetStore.listSets())
    {
        auto* sObj = new juce::DynamicObject();
        sObj->setProperty ("id", s.id);
        sObj->setProperty ("name", s.name);
        sObj->setProperty ("bpm", s.bpm);
        setsArr.add (juce::var (sObj));
    }
    obj->setProperty ("sets", juce::var (setsArr));

    // Compact chain list for Jam Mode instrument strips & sequencer target picker.
    juce::Array<juce::var> chainsArr;
    {
        const juce::ScopedLock sl (chainLock);
        for (const auto& ch : chains)
        {
            auto* cObj = new juce::DynamicObject();
            cObj->setProperty ("id", ch->getChainId());
            cObj->setProperty ("name", ch->getName());
            cObj->setProperty ("muted", ch->isMuted());
            cObj->setProperty ("inputMuted", ch->isInputMuted());
            cObj->setProperty ("wantsMidi", ch->wantsMidiPass());
            cObj->setProperty ("volumeDb", static_cast<double> (ch->getVolumeDb()));
            chainsArr.add (juce::var (cObj));
        }
    }
    obj->setProperty ("chains", juce::var (chainsArr));

    return juce::var (obj);
}

void BluePrinterAudioProcessor::setJamRunning (bool enabled)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    if (enabled)
    {
        // Order matters: reset phase and sample pos BEFORE flipping jamRunning
        // so the very first audio block sees pos=0 and lastStepIndex=-1.
        stepSequencer.resetPhase();
        stepSequencer.setRunning (true);
        jamSamplePos.store (0, std::memory_order_release);
        jamRunning.store (true, std::memory_order_release);
        setMidiClockEnabled (true);
    }
    else
    {
        jamRunning.store (false, std::memory_order_release);
        stepSequencer.setRunning (false);
        setMidiClockEnabled (false);
    }
    listeners.call ([](Listener& l)
    {
        l.transportChanged();
        l.jamStateChanged();
    });
}

void BluePrinterAudioProcessor::jamQueuePattern (int patternIndex)
{
    stepSequencer.queuePattern (patternIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamToggleStep (int laneIndex, int patternIndex, int stepIndex)
{
    stepSequencer.toggleStep (laneIndex, patternIndex, stepIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetStep (int laneIndex, int patternIndex, int stepIndex,
                                            bool active, int note, int velocity, bool accent, float gate)
{
    StepSequencer::Step st;
    st.active = active;
    st.note = note;
    st.velocity = velocity;
    st.accent = accent;
    st.gateFraction = gate;
    stepSequencer.setStep (laneIndex, patternIndex, stepIndex, st);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPatternLength (int laneIndex, int patternIndex, int lengthSteps)
{
    stepSequencer.setPatternLength (laneIndex, patternIndex, lengthSteps);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamClearPattern (int laneIndex, int patternIndex)
{
    stepSequencer.clearPattern (laneIndex, patternIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamGeneratePattern (int laneIndex, int patternIndex,
                                                    const juce::String& kind, int note, int pulses)
{
    if (kind == "fourOnFloor")
        stepSequencer.fillFourOnFloor (laneIndex, patternIndex, note);
    else if (kind == "offbeatHats")
        stepSequencer.fillOffbeatHats (laneIndex, patternIndex, note);
    else if (kind == "rollingBass")
        stepSequencer.fillRollingBass (laneIndex, patternIndex, note >= 0 ? note : 36);
    else if (kind == "euclidean")
        stepSequencer.fillEuclidean (laneIndex, patternIndex, pulses > 0 ? pulses : 5, 16, 0, note);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetLaneConfig (int laneIndex, const juce::String& name,
                                                  const juce::String& mode, const juce::String& targetKind,
                                                  const juce::String& targetChainId, int midiChannel, int defaultNote)
{
    stepSequencer.setLaneConfig (
        laneIndex, name,
        mode == "melodic" ? StepSequencer::LaneMode::Melodic : StepSequencer::LaneMode::Drum,
        targetKind == "midiOut" ? StepSequencer::TargetKind::MidiOut : StepSequencer::TargetKind::Chain,
        targetChainId, midiChannel, defaultNote);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetLaneMuted (int laneIndex, bool muted)
{
    stepSequencer.setLaneMuted (laneIndex, muted);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamPreviewNote (int laneIndex, int note, int velocity)
{
    const auto lane = stepSequencer.getLaneCopy (laneIndex);
    if (lane.targetKind == StepSequencer::TargetKind::MidiOut && ! midiClockOutput.isOpen())
        midiClockOutput.open();
    stepSequencer.triggerPreviewNote (laneIndex, note, velocity);
}

void BluePrinterAudioProcessor::jamAddLane (int cloneFromLane)
{
    if (stepSequencer.addLane (cloneFromLane) >= 0)
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamRemoveLane (int laneIndex)
{
    if (stepSequencer.removeLane (laneIndex))
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamTogglePolyNote (int laneIndex, int patternIndex, int stepIndex,
                                                   int note, int lengthSteps, int velocity)
{
    const bool added = stepSequencer.togglePolyNote (laneIndex, patternIndex, stepIndex,
                                                     note, lengthSteps, velocity);
    if (added)
        jamPreviewNote (laneIndex, note, velocity);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetPolyNote (int laneIndex, int patternIndex, int stepIndex,
                                                int note, int lengthSteps, int velocity)
{
    if (stepSequencer.setPolyNote (laneIndex, patternIndex, stepIndex,
                                   note, lengthSteps, velocity))
        listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamSetRecordLane (int laneIndex)
{
    stepSequencer.setRecordArmedLane (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopRecord (int laneIndex)
{
    jamLooper.triggerLaneRecord (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopPlayToggle (int laneIndex)
{
    jamLooper.triggerLanePlayToggle (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetBars (int laneIndex, int bars)
{
    jamLooper.setLaneLengthBars (laneIndex, bars);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetMuted (int laneIndex, bool muted)
{
    jamLooper.setLaneMuted (laneIndex, muted);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopSetGainDb (int laneIndex, float db)
{
    jamLooper.setLaneGainDb (laneIndex, db);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

void BluePrinterAudioProcessor::jamLoopClear (int laneIndex)
{
    jamLooper.clearLane (laneIndex);
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
}

bool BluePrinterAudioProcessor::saveJamSet (const juce::String& name, const juce::String& existingId,
                                            juce::String& outId, juce::String& outError)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    JamSetDocument doc;
    doc.id = existingId;
    doc.name = name;
    doc.bpm = static_cast<double> (bpm.load (std::memory_order_acquire));
    doc.sequencerState = stepSequencer.toVar();
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
        doc.loopLaneBars[static_cast<size_t> (i)] = jamLooper.getLaneStatus (i).lengthBars;

    if (! jamSetStore.saveSet (doc, outId, outError))
        return false;

    activeJamSetId = outId;
    activeJamSetName = doc.name.trim().isNotEmpty() ? doc.name.trim() : outId;
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::loadJamSet (const juce::String& id, juce::String& outError)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    JamSetDocument doc;
    if (! jamSetStore.loadSet (id, doc, outError))
        return false;

    setBpm (static_cast<float> (doc.bpm));
    stepSequencer.fromVar (doc.sequencerState);
    for (int i = 0; i < MultiTrackLooper::maxLanes; ++i)
        jamLooper.setLaneLengthBars (i, doc.loopLaneBars[static_cast<size_t> (i)]);

    activeJamSetId = doc.id;
    activeJamSetName = doc.name;
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::deleteJamSet (const juce::String& id)
{
    if (jamSetStore.getDirectory() == juce::File())
        jamSetStore.setDirectory (juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                                      .getChildFile ("Retrokielto")
                                      .getChildFile ("jam-sets"));

    if (! jamSetStore.deleteSet (id))
        return false;
    if (activeJamSetId == id)
    {
        activeJamSetId.clear();
        activeJamSetName.clear();
    }
    listeners.call ([](Listener& l) { l.jamStateChanged(); });
    return true;
}

bool BluePrinterAudioProcessor::bounceJamToLibrary (const juce::String& name, juce::String& outError)
{
    juce::AudioBuffer<float> mix;
    if (! jamLooper.bounceMixTo (mix))
    {
        outError = "No active jam loops to bounce. Record at least one loop lane first.";
        return false;
    }

    const juce::String title = name.trim().isNotEmpty()
        ? name.trim().substring (0, 64)
        : (activeJamSetName.isNotEmpty() ? (activeJamSetName + " bounce") : "Jam Bounce");

    auto snippet = library.addSnippet (
        std::make_shared<juce::AudioBuffer<float>> (std::move (mix)),
        currentSampleRate, title);
    if (snippet == nullptr)
    {
        outError = "Could not add jam bounce to library.";
        return false;
    }

    if (libraryFolder.isDirectory())
    {
        juce::String savedPath, saveErr;
        if (library.saveSnippetToFolder (*snippet, libraryFolder, savedPath, saveErr))
            library.markSaved (snippet->id, savedPath);
    }

    listeners.call ([](Listener& l) { l.libraryChanged(); });
    return true;
}
