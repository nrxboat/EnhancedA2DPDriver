using System.Runtime.InteropServices;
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

    public App()
    {
        _ = SetCurrentProcessExplicitAppUserModelID(AppUserModelId);
        InitializeComponent();
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        _window = new MainWindow();
        _window.Activate();
    }
}
