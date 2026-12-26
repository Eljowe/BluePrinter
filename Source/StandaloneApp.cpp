/*
  ==============================================================================

    Custom standalone application shell for BluePrinter
    (JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP=1, standalone target only).

    The stock JUCE standalone shell caps two things this app needs:

      1. The Audio/MIDI Settings dialog derives its channel limits from
         the processor's DEFAULT bus layout (7.1 = 8 channels), so a
         16/32-channel interface can never be opened wider than 8ch.
         BluePrinterStandaloneFilterWindow intercepts Options ->
         Audio/MIDI Settings and opens an equivalent dialog limited to
         ChainRouting::maxBusChannels (32 in / 32 out) instead.

      2. The stock holder registers the AudioProcessorPlayer for ALL
         MIDI inputs merged into one stream, so a chain cannot listen
         to one physical device. StandaloneMidiRouter unregisters the
         player and registers itself per device, tagging every event
         with its source device index into the processor's lock-free
         FIFO (see BluePrinterAudioProcessor::pushStandaloneMidiMessage).

    Settings storage is byte-identical to the stock shell
    (ApplicationProperties with filenameSuffix ".settings"), so
    existing BluePrinter.settings files load unchanged. The shell
    structure mirrors juce::StandaloneFilterApp in
    juce_audio_plugin_client_Standalone.cpp, with the holder, window
    and app subclassed here.

  ==============================================================================
*/

#include <JuceHeader.h>

#if JucePlugin_Build_Standalone

#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>
#include "PluginProcessor.h"
#include "ChainRouting.h"

namespace
{

//==============================================================================
/** Per-MIDI-device router: replaces the stock holder's merged MIDI feed.

    Owns one registration per enabled MIDI input device and pushes
    (deviceIndex, message) into the processor's lock-free FIFO from the
    MIDI device threads. deviceIndex is the index into the enabled-name
    list published to the processor (same order), or -1 when the source
    cannot be matched (duplicate names, hot-unplug race). The device
    list is guarded by a CriticalSection: refresh runs on the message
    thread, lookups on MIDI threads use tryEnter with an All-devices
    fallback so a device thread never blocks.

    Note: MidiDeviceInfo names are not guaranteed unique by JUCE/the OS;
    lookups try the stable identifier first, then the name.
*/
class StandaloneMidiRouter final : public juce::MidiInputCallback,
                                   private juce::ChangeListener
{
public:
    StandaloneMidiRouter (juce::AudioDeviceManager& managerToUse,
                          BluePrinterAudioProcessor& processorToUse)
        : deviceManager (managerToUse), processor (processorToUse)
    {
        deviceManager.addChangeListener (this);
        refreshDevices();
    }

    ~StandaloneMidiRouter() override
    {
        deviceManager.removeChangeListener (this);
        for (auto& info : registeredDevices)
            deviceManager.removeMidiInputDeviceCallback (info.identifier, this);
        processor.setStandaloneMidiRouterActive (false);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StandaloneMidiRouter)

    // juce::MidiInputCallback (MIDI device threads — never block).
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override
    {
        if (source == nullptr)
            return;

        processor.pushStandaloneMidiMessage (deviceIndexFor (*source), message);
    }

private:
    // juce::ChangeListener (message thread): the enabled MIDI device set
    // changed (dialog toggle, device plug/unplug while enabled).
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refreshDevices(); }

    int deviceIndexFor (const juce::MidiInput& source) const noexcept
    {
        // MIDI thread: never block on a refresh in progress — fall back
        // to All Devices (-1) for this one event.
        if (! devicesLock.tryEnter())
            return -1;

        const auto identifier = source.getIdentifier();
        for (int i = 0; i < registeredDevices.size(); ++i)
            if (registeredDevices.getReference (i).identifier == identifier)
            {
                devicesLock.exit();
                return i;
            }

        const auto name = source.getName();
        for (int i = 0; i < registeredDevices.size(); ++i)
            if (registeredDevices.getReference (i).name == name)
            {
                devicesLock.exit();
                return i;
            }

        devicesLock.exit();
        return -1;
    }

    // Message thread: reconcile registrations with the currently
    // enabled devices and publish the name list to the processor.
    void refreshDevices()
    {
        juce::Array<juce::MidiDeviceInfo> enabled;
        juce::StringArray enabledNames;
        for (auto& info : juce::MidiInput::getAvailableDevices())
        {
            if (deviceManager.isMidiInputDeviceEnabled (info.identifier))
            {
                enabled.add (info);
                enabledNames.add (info.name);
            }
        }

        juce::Array<juce::MidiDeviceInfo> oldDevices;
        {
            const juce::ScopedLock sl (devicesLock);
            if (enabled == registeredDevices)
                return;
            oldDevices = registeredDevices;
            registeredDevices = enabled;
        }

        for (auto& info : oldDevices)
            deviceManager.removeMidiInputDeviceCallback (info.identifier, this);
        for (auto& info : registeredDevices)
            deviceManager.addMidiInputDeviceCallback (info.identifier, this);

        processor.setAvailableMidiInputDevices (enabledNames);
        processor.setStandaloneMidiRouterActive (true);
    }

    juce::AudioDeviceManager& deviceManager;
    BluePrinterAudioProcessor& processor;
    mutable juce::CriticalSection devicesLock;
    juce::Array<juce::MidiDeviceInfo> registeredDevices;
};

//==============================================================================
/** StandalonePluginHolder limited to 32-in/32-out channel configuration
    and owning the per-device MIDI router. */
class BluePrinterStandalonePluginHolder final : public juce::StandalonePluginHolder
{
public:
    BluePrinterStandalonePluginHolder (juce::PropertySet* settingsToUse,
                                       bool takeOwnershipOfSettings)
        : juce::StandalonePluginHolder (settingsToUse, takeOwnershipOfSettings,
                                        juce::String{}, nullptr, makeChannelConfig())
    {
        // The base constructor's setupAudioDevices() registered the
        // AudioProcessorPlayer for ALL MIDI inputs ({}). Unregister it
        // BEFORE the router registers per-device callbacks, so no
        // message is ever delivered twice (the router feeds the
        // processor directly; the player keeps audio only).
        deviceManager.removeMidiInputDeviceCallback ({}, &player);

        if (auto* bp = getBluePrinterProcessor())
            midiRouter = std::make_unique<StandaloneMidiRouter> (deviceManager, *bp);
    }

    ~BluePrinterStandalonePluginHolder() override
    {
        // Detach the router (device callbacks + ChangeListener) while
        // the processor is still alive; the base destructor then saves
        // and shuts down the audio devices.
        midiRouter.reset();
        if (auto* bp = getBluePrinterProcessor())
            bp->setStandaloneMidiRouterActive (false);
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BluePrinterStandalonePluginHolder)

    BluePrinterAudioProcessor* getBluePrinterProcessor() const noexcept
    {
        return dynamic_cast<BluePrinterAudioProcessor*> (processor.get());
    }

    /** Stock-equivalent Audio/MIDI Settings dialog, but with the channel
        limits raised to ChainRouting::maxBusChannels (32 in / 32 out)
        instead of the default-bus 7.1 cap. */
    void showBluePrinterAudioSettingsDialog()
    {
        auto content = std::make_unique<SettingsComponent> (*this);
        content->setSize (500, 550);
        content->setToRecommendedSize();

        juce::DialogWindow::LaunchOptions o;
        o.content.setOwned (content.release());
        o.dialogTitle = TRANS ("Audio/MIDI Settings");
        o.dialogBackgroundColour = o.content->getLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId);
        o.escapeKeyTriggersCloseButton = true;
        o.useNativeTitleBar = true;
        o.resizable = false;
        o.launchAsync();
    }

    // Shadows the non-virtual base method for derived-type callers. The
    // stock window calls the base version through its
    // StandalonePluginHolder member, which is why the window subclass
    // below routes Options -> Audio/MIDI Settings here instead.
    void showAudioSettingsDialog() { showBluePrinterAudioSettingsDialog(); }

private:
    static juce::Array<PluginInOuts> makeChannelConfig()
    {
        return { PluginInOuts { static_cast<short> (ChainRouting::maxBusChannels),
                                static_cast<short> (ChainRouting::maxBusChannels) } };
    }

    // Mirrors the stock holder's private SettingsComponent: device
    // selector plus the feedback-loop mute toggle, auto-sized to the
    // selector's preferred height.
    class SettingsComponent final : public juce::Component
    {
    public:
        explicit SettingsComponent (BluePrinterStandalonePluginHolder& holderToUse)
            : owner (holderToUse),
              deviceSelector (holderToUse.deviceManager,
                              0, ChainRouting::maxBusChannels,
                              0, ChainRouting::maxBusChannels,
                              true,
                              (holderToUse.processor.get() != nullptr && holderToUse.processor->producesMidi()),
                              true, false),
              shouldMuteLabel ("Feedback Loop:", "Feedback Loop:"),
              shouldMuteButton ("Mute audio input")
        {
            setOpaque (true);

            shouldMuteButton.setClickingTogglesState (true);
            shouldMuteButton.getToggleStateValue().referTo (owner.shouldMuteInput);

            addAndMakeVisible (deviceSelector);

            if (owner.getProcessorHasPotentialFeedbackLoop())
            {
                addAndMakeVisible (shouldMuteButton);
                addAndMakeVisible (shouldMuteLabel);

                shouldMuteLabel.attachToComponent (&shouldMuteButton, true);
            }
        }

        void paint (juce::Graphics& g) override
        {
            g.fillAll (getLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId));
        }

        void resized() override
        {
            const juce::ScopedValueSetter<bool> scope (isResizing, true);

            auto r = getLocalBounds();

            if (owner.getProcessorHasPotentialFeedbackLoop())
            {
                auto itemHeight = deviceSelector.getItemHeight();
                auto extra = r.removeFromTop (itemHeight);

                auto separatorHeight = (itemHeight >> 1);
                shouldMuteButton.setBounds (extra.proportionOfWidth (0.35f), separatorHeight,
                                            extra.proportionOfWidth (0.60f), deviceSelector.getItemHeight());
                r.removeFromTop (separatorHeight);
            }

            deviceSelector.setBounds (r);
        }

        void childBoundsChanged (juce::Component* childComp) override
        {
            if (! isResizing && childComp == &deviceSelector)
                setToRecommendedSize();
        }

        void setToRecommendedSize()
        {
            const auto extraHeight = [&]
            {
                if (! owner.getProcessorHasPotentialFeedbackLoop())
                    return 0;

                const auto itemHeight = deviceSelector.getItemHeight();
                const auto separatorHeight = (itemHeight >> 1);
                return itemHeight + separatorHeight;
            }();

            setSize (getWidth(), deviceSelector.getHeight() + extraHeight);
        }

    private:
        BluePrinterStandalonePluginHolder& owner;
        juce::AudioDeviceSelectorComponent deviceSelector;
        juce::Label shouldMuteLabel;
        juce::ToggleButton shouldMuteButton;
        bool isResizing = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (SettingsComponent)
    };

    std::unique_ptr<StandaloneMidiRouter> midiRouter;
};

//==============================================================================
/** StandaloneFilterWindow whose Options menu opens the 32-channel
    Audio/MIDI Settings dialog. The base class's buttonClicked is
    private but virtual, so overriding it here intercepts the Options
    button without touching JUCE; the menu contents and the other
    results (save/load state, reset) behave exactly like stock. */
class BluePrinterStandaloneFilterWindow final : public juce::StandaloneFilterWindow
{
public:
    BluePrinterStandaloneFilterWindow (const juce::String& title,
                                       juce::Colour backgroundColour,
                                       std::unique_ptr<BluePrinterStandalonePluginHolder> holderIn)
        : juce::StandaloneFilterWindow (title, backgroundColour, std::move (holderIn))
    {
    }

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (BluePrinterStandaloneFilterWindow)

    void handleMenuResult (int result)
    {
        switch (result)
        {
            case 1:
            {
                // Audio/MIDI Settings: our 32-channel dialog, not the
                // stock default-bus-capped one.
                if (auto* holder = getBluePrinterHolder())
                    holder->showBluePrinterAudioSettingsDialog();
                else
                    pluginHolder->showAudioSettingsDialog();
                break;
            }
            case 2:  pluginHolder->askUserToSaveState();  break;
            case 3:  pluginHolder->askUserToLoadState();  break;
            case 4:  resetToDefaultState();              break;
            default: break;
        }
    }

private:
    void buttonClicked (juce::Button* button) override
    {
        juce::PopupMenu m;
        m.addItem (1, TRANS ("Audio/MIDI Settings..."));
        m.addSeparator();
        m.addItem (2, TRANS ("Save current state..."));
        m.addItem (3, TRANS ("Load a saved state..."));
        m.addSeparator();
        m.addItem (4, TRANS ("Reset to default state"));

        const juce::Component::SafePointer<BluePrinterStandaloneFilterWindow> safeThis (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (button),
                         [safeThis] (int result)
                         {
                             if (safeThis != nullptr && result != 0)
                                 safeThis->handleMenuResult (result);
                         });
    }

    BluePrinterStandalonePluginHolder* getBluePrinterHolder() noexcept
    {
        return dynamic_cast<BluePrinterStandalonePluginHolder*> (pluginHolder.get());
    }
};

//==============================================================================
/** JUCEApplication shell mirroring juce::StandaloneFilterApp, with the
    BluePrinter holder/window and identical PropertiesFile options so
    existing .settings files remain fully compatible. */
class BluePrinterStandaloneApp final : public juce::JUCEApplication
{
public:
    BluePrinterStandaloneApp()
    {
        juce::PropertiesFile::Options options;

        options.applicationName     = juce::CharPointer_UTF8 (JucePlugin_Name);
        options.filenameSuffix      = ".settings";
        options.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        options.folderName          = "~/.config";
       #else
        options.folderName          = "";
       #endif

        appProperties.setStorageParameters (options);
    }

    const juce::String getApplicationName() override              { return juce::CharPointer_UTF8 (JucePlugin_Name); }
    const juce::String getApplicationVersion() override           { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override                    { return true; }
    void anotherInstanceStarted (const juce::String&) override    {}

    void initialise (const juce::String&) override
    {
        mainWindow = createWindow();

        if (mainWindow != nullptr)
        {
           #if JUCE_STANDALONE_FILTER_WINDOW_USE_KIOSK_MODE
            juce::Desktop::getInstance().setKioskModeComponent (mainWindow.get(), false);
           #endif

            mainWindow->setVisible (true);
        }
        else
        {
            pluginHolder = createPluginHolder();
        }
    }

    void shutdown() override
    {
        pluginHolder = nullptr;
        mainWindow = nullptr;
        appProperties.saveIfNeeded();
    }

    void systemRequestedQuit() override
    {
        if (pluginHolder != nullptr)
            pluginHolder->savePluginState();

        if (mainWindow != nullptr)
            mainWindow->pluginHolder->savePluginState();

        if (juce::ModalComponentManager::getInstance()->cancelAllModalComponents())
        {
            juce::Timer::callAfterDelay (100, []()
            {
                if (auto* app = juce::JUCEApplicationBase::getInstance())
                    app->systemRequestedQuit();
            });
        }
        else
        {
            quit();
        }
    }

private:
    std::unique_ptr<BluePrinterStandaloneFilterWindow> createWindow()
    {
        if (juce::Desktop::getInstance().getDisplays().displays.isEmpty())
        {
            // No displays are available, so no window will be created!
            jassertfalse;
            return nullptr;
        }

        return std::make_unique<BluePrinterStandaloneFilterWindow> (
            getApplicationName(),
            juce::LookAndFeel::getDefaultLookAndFeel().findColour (juce::ResizableWindow::backgroundColourId),
            createPluginHolder());
    }

    std::unique_ptr<BluePrinterStandalonePluginHolder> createPluginHolder()
    {
        return std::make_unique<BluePrinterStandalonePluginHolder> (appProperties.getUserSettings(), false);
    }

    juce::ApplicationProperties appProperties;
    std::unique_ptr<BluePrinterStandaloneFilterWindow> mainWindow;
    std::unique_ptr<BluePrinterStandalonePluginHolder> pluginHolder;
};

} // namespace

START_JUCE_APPLICATION (BluePrinterStandaloneApp)

#endif // JucePlugin_Build_Standalone
