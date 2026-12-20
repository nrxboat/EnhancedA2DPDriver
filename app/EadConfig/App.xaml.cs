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

    [DllImport("shell32.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int SetCurrentProcessExplicitAppUserModelID(string appId);

    private Window? _window;
    private Mutex? _instanceMutex;

    public App()
    {
        _ = SetCurrentProcessExplicitAppUserModelID(AppUserModelId);
        InitializeComponent();
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        _instanceMutex = new Mutex(true, @"Local\EnhancedA2dpDriver.Config", out bool createdNew);
        if (!createdNew)
        {
            _instanceMutex.Dispose();
            _instanceMutex = null;
            Application.Current.Exit();
            return;
        }

        var window = new MainWindow();
        _window = window;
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
