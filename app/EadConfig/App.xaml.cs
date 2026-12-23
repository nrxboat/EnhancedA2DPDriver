using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.UI.Xaml;

namespace EadConfig;

public partial class App : Application
{
    // Must be set before any window is created. Without an explicit AUMID an
    // unpackaged app is grouped by exe path, so Explorer's taskbar button can
    // keep showing a stale icon after the exe is rebuilt with a new icon.
    private const string AppUserModelId = "EnhancedA2dpDriver.Config";
    private const string InstanceMutexName = @"Local\EnhancedA2dpDriver.Config";
    private const string ActivateEventName = @"Local\EnhancedA2dpDriver.Config.Activate";

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SetCurrentProcessExplicitAppUserModelID(string appId);

    private MainWindow? _window;
    private Mutex? _instanceMutex;
    private EventWaitHandle? _activateEvent;
    private RegisteredWaitHandle? _activateWait;

    public App()
    {
        _ = SetCurrentProcessExplicitAppUserModelID(AppUserModelId);
        InitializeComponent();
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        _instanceMutex = new Mutex(true, InstanceMutexName, out bool createdNew);
        if (!createdNew)
        {
            // A second launch should bring the existing window (possibly hidden
            // in the tray) back instead of silently doing nothing.
            for (int attempt = 0; attempt < 10; attempt++)
            {
                try
                {
                    using EventWaitHandle? signal = EventWaitHandle.OpenExisting(ActivateEventName);
                    signal.Set();
                    break;
                }
                catch (WaitHandleCannotBeOpenedException)
                {
                    Thread.Sleep(50);
                }
                catch
                {
                    break;
                }
            }
            _instanceMutex.Dispose();
            _instanceMutex = null;
            Application.Current.Exit();
            return;
        }

        _activateEvent = new EventWaitHandle(false, EventResetMode.AutoReset, ActivateEventName);
        var window = new MainWindow();
        _window = window;
        _activateWait = ThreadPool.RegisterWaitForSingleObject(
            _activateEvent,
            (_, _) => _window?.ShowFromTray(),
            null,
            Timeout.Infinite,
            false);
        window.InitializeTray();

        bool minimized = false;
        foreach (string arg in Environment.GetCommandLineArgs())
        {
            if (string.Equals(arg, "--minimized", StringComparison.OrdinalIgnoreCase))
            {
                minimized = true;
                break;
            }
        }
        if (minimized)
        {
            window.StartMinimized();
        }
        else
        {
            window.Activate();
        }
    }
}
