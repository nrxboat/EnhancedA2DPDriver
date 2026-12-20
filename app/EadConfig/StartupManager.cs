using Microsoft.Win32;

namespace EadConfig;

/// <summary>
/// Per-user "start with Windows" registration (HKCU Run).  The app is
/// unpackaged, so this avoids requiring elevation or an installer.
/// </summary>
internal static class StartupManager
{
    private const string RunKeyPath = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string ValueName = "EadConfig";

    public static bool IsEnabled()
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.OpenSubKey(RunKeyPath, false);
            return key?.GetValue(ValueName) is string value && value.Length > 0;
        }
        catch
        {
            return false;
        }
    }

    public static void SetEnabled(bool enabled)
    {
        try
        {
            using RegistryKey? key = Registry.CurrentUser.CreateSubKey(RunKeyPath, true);
            if (key == null)
            {
                return;
            }
            if (enabled)
            {
                string exe = Environment.ProcessPath ?? "";
                if (exe.Length != 0)
                {
                    key.SetValue(ValueName, $"\"{exe}\" --minimized", RegistryValueKind.String);
                }
            }
            else
            {
                key.DeleteValue(ValueName, false);
            }
        }
        catch
        {
            // Best effort; the toggle remains a local preference.
        }
    }
}
