using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using Microsoft.UI.Composition.SystemBackdrops;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;
using WinRT.Interop;

namespace EadConfig;

public sealed partial class MainWindow : Window
{
    private readonly AppSettings _settings;
    private readonly DispatcherQueue _queue;
    private readonly DispatcherQueueTimer _timer;
    private readonly DispatcherQueueTimer _infoTimer;
    private TrayIcon? _tray;
    private bool _allowClose;
    private sealed class DeviceEntry
    {
        public string Path = "";
        public EadDeviceInfo Info;
        public EadStatusData Status;
        public string Key = "";
        public string Display = "";
    }

    private bool _connected;
    private bool _suppressSettingEvents;
    private bool _windowSized;
    private string? _activeCtlPath;
    private string? _activeDeviceKey;
    private List<DeviceEntry> _devices = new();
    private readonly HashSet<string> _pushedDeviceTokens = new();
    private string _deviceListSignature = "";
    private DeviceSettings _currentDeviceSettings = new();
    private string _stressKey = "";
    private bool _wasActive;
    private DateTime _activeSince = DateTime.MinValue;
    private uint _lastResyncs;
    private uint _lastFailedPackets;
    private DateTime _stressUntil = DateTime.MinValue;
    private string _stressMessage = "";

    public MainWindow()
    {
        InitializeComponent();
        Title = "Enhanced A2DP Driver 配置";
        ApplyWindowIcon();

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);
        ApplyBackdrop();
        RootGrid.ActualThemeChanged += (_, _) => UpdateTitleBarColors();

        _settings = AppSettings.Load();
        _activeDeviceKey = _settings.LastDeviceKey;
        LoadSettingsIntoControls(_settings.GetDeviceSettings(_activeDeviceKey ?? ""));

        _queue = DispatcherQueue.GetForCurrentThread();
        _timer = _queue.CreateTimer();
        _timer.Interval = TimeSpan.FromMilliseconds(1000);
        _timer.Tick += (_, _) => Poll();
        _timer.Start();

        _infoTimer = _queue.CreateTimer();
        _infoTimer.Interval = TimeSpan.FromSeconds(3);
        _infoTimer.IsRepeating = false;
        _infoTimer.Tick += (_, _) =>
        {
            if (ApplyInfoBar.Severity == InfoBarSeverity.Success)
            {
                ApplyInfoBar.IsOpen = false;
            }
        };

        Poll();
    }

    private void ApplyWindowIcon()
    {
        try
        {
            string iconPath = Path.Combine(AppContext.BaseDirectory, "Assets", "EadConfig.ico");
            if (File.Exists(iconPath))
            {
                AppWindow.SetIcon(iconPath);
            }
        }
        catch
        {
            // Cosmetic: the exe's embedded icon still supplies the default window icon.
        }
    }

    private void ApplyBackdrop()
    {
        try
        {
            if (MicaController.IsSupported())
            {
                SystemBackdrop = new MicaBackdrop();
                return;
            }
        }
        catch
        {
            // Fall through to the solid theme-aware background below.
        }

        try
        {
            RootGrid.Background = (Brush)Application.Current.Resources["SolidBackgroundFillColorBaseBrush"];
        }
        catch
        {
            bool dark = Application.Current.RequestedTheme == ApplicationTheme.Dark;
            RootGrid.Background = new SolidColorBrush(
                dark ? Windows.UI.Color.FromArgb(255, 32, 32, 32)
                     : Windows.UI.Color.FromArgb(255, 243, 243, 243));
        }
    }

    private void UpdateTitleBarColors()
    {
        try
        {
            bool dark = RootGrid.ActualTheme == ElementTheme.Dark;
            Microsoft.UI.Windowing.AppWindowTitleBar bar = AppWindow.TitleBar;

            bar.ButtonBackgroundColor = Windows.UI.Color.FromArgb(0, 0, 0, 0);
            bar.ButtonInactiveBackgroundColor = Windows.UI.Color.FromArgb(0, 0, 0, 0);
            bar.ButtonForegroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 255, 255, 255)
                : Windows.UI.Color.FromArgb(255, 0, 0, 0);
            bar.ButtonInactiveForegroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 160, 160, 160)
                : Windows.UI.Color.FromArgb(255, 110, 110, 110);
            bar.ButtonHoverBackgroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 45, 45, 45)
                : Windows.UI.Color.FromArgb(255, 230, 230, 230);
            bar.ButtonHoverForegroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 255, 255, 255)
                : Windows.UI.Color.FromArgb(255, 0, 0, 0);
            bar.ButtonPressedBackgroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 60, 60, 60)
                : Windows.UI.Color.FromArgb(255, 210, 210, 210);
            bar.ButtonPressedForegroundColor = dark
                ? Windows.UI.Color.FromArgb(255, 255, 255, 255)
                : Windows.UI.Color.FromArgb(255, 0, 0, 0);
        }
        catch
        {
            // Caption-button colors are cosmetic; ignore on hosts that refuse it.
        }
    }

    private void RootGrid_Loaded(object sender, RoutedEventArgs e)
    {
        UpdateTitleBarColors();

        if (_windowSized)
        {
            return;
        }
        _windowSized = true;

        try
        {
            // AppWindow works in physical pixels; size in effective pixels so the
            // layout keeps the same visual proportions at any display scale.
            double scale = RootGrid.XamlRoot?.RasterizationScale ?? 1.0;
            int wantW = (int)Math.Round(1100 * scale);
            int wantH = (int)Math.Round(980 * scale);
            int margin = (int)Math.Round(48 * scale);

            DisplayArea display = DisplayArea.GetFromWindowId(AppWindow.Id, DisplayAreaFallback.Primary);
            RectInt32 work = display.WorkArea;
            int w = Math.Min(wantW, Math.Max((int)Math.Round(640 * scale), work.Width - margin));
            int h = Math.Min(wantH, Math.Max((int)Math.Round(480 * scale), work.Height - margin));

            AppWindow.Resize(new SizeInt32(w, h));
            int x = work.X + Math.Max(0, (work.Width - w) / 2);
            int y = work.Y + Math.Max(0, (work.Height - h) / 2);
            AppWindow.Move(new PointInt32(x, y));
        }
        catch
        {
            // Sizing/centering is cosmetic; ignore on hosts that refuse it.
        }
    }

    private static string CodecName(uint codec) => codec switch
    {
        1 => "SBC",
        2 => "LDAC",
        3 => "LHDC V5",
        _ => "无",
    };

    private static string LhdcQualityName(uint quality) => quality switch
    {
        1 => "400 kbps",
        2 => "500 kbps",
        3 => "900 kbps",
        4 => "1000 kbps",
        _ => "—",
    };

    private static string LhdcQualityConfigName(uint quality) => quality == 0
        ? "自动（AUTO）"
        : LhdcQualityName(quality);

    private static string QualityName(uint eqmid) => eqmid switch
    {
        0 => "HQ（最高音质）",
        1 => "SQ（标准音质）",
        2 => "MQ（连接优先）",
        3 => "自动（ABR）",
        _ => "—",
    };

    private static string PreferredName(uint pref) => pref switch
    {
        1 => "仅 SBC",
        2 => "仅 LDAC",
        3 => "仅 LHDC V5",
        _ => "自动（LDAC / LHDC 同级，回退 SBC）",
    };

    // AVDTP media-codec sampling-frequency masks.  The app decodes the raw
    // advertised bits (see include/avdtp.h); advertised rates are not a
    // guarantee that every rate is accepted (LHDC extended mode on OPPO).
    private static string MaskRates(uint mask, params (uint Bit, string Name)[] rates)
    {
        var names = new List<string>();
        foreach (var rate in rates)
        {
            if ((mask & rate.Bit) != 0)
            {
                names.Add(rate.Name);
            }
        }
        return string.Join("/", names);
    }

    private static string SinkSupportedRates(uint sbcMask, uint ldacMask, uint lhdcMask)
    {
        var parts = new List<string>();
        string sbc = MaskRates(sbcMask,
            (0x08u, "16"), (0x04u, "32"), (0x02u, "44.1"), (0x01u, "48"));
        if (sbc.Length != 0)
        {
            parts.Add($"SBC {sbc} kHz");
        }
        string ldac = MaskRates(ldacMask,
            (0x20u, "44.1"), (0x10u, "48"), (0x08u, "88.2"),
            (0x04u, "96"), (0x02u, "176.4"), (0x01u, "192"));
        if (ldac.Length != 0)
        {
            parts.Add($"LDAC {ldac} kHz");
        }
        string lhdc = MaskRates(lhdcMask,
            (0x20u, "44.1"), (0x10u, "48"), (0x04u, "96"), (0x01u, "192"));
        if (lhdc.Length != 0)
        {
            parts.Add($"LHDC V5 {lhdc} kHz");
        }
        return parts.Count != 0
            ? string.Join("；", parts)
            : "—（尚未读取到耳机的 AVDTP 能力，建立流后显示）";
    }

    private static string FormatAddress(uint low, uint high)
    {
        ulong value = ((ulong)high << 32) | low;
        return string.Join(":", Enumerable.Range(0, 6).Select(i =>
            ((value >> ((5 - i) * 8)) & 0xFF).ToString("X2", CultureInfo.InvariantCulture)));
    }

    private static string DeviceDisplay(EadDeviceInfo info, string path)
    {
        string name = string.IsNullOrWhiteSpace(info.Name) ? "蓝牙音频设备" : info.Name.Trim();
        if (info.AddressLow != 0 || info.AddressHigh != 0)
        {
            return $"EAD - {name} ({FormatAddress(info.AddressLow, info.AddressHigh)})";
        }
        return $"EAD - {name} ({path})";
    }

    private void LoadSettingsIntoControls(DeviceSettings settings)
    {
        _currentDeviceSettings = settings;
        _suppressSettingEvents = true;
        CodecCombo.SelectedIndex = (int)settings.PreferredCodecValue;
        QualityCombo.SelectedIndex = (int)settings.LdacEqmidValue;
        LhdcQualityCombo.SelectedIndex = (int)settings.LhdcQualityValue;
        TestToneSwitch.IsOn = settings.TestTone;
        StartupSwitch.IsOn = StartupManager.IsEnabled();
        _suppressSettingEvents = false;
    }

    public void InitializeTray()
    {
        if (_tray != null)
        {
            return;
        }
        IntPtr hwnd = WindowNative.GetWindowHandle(this);
        _tray = new TrayIcon(hwnd, ShowFromTray, ExitApplication);
        AppWindow.Closing += OnAppWindowClosing;
    }

    private void OnAppWindowClosing(AppWindow sender, AppWindowClosingEventArgs args)
    {
        if (_allowClose)
        {
            return;
        }
        args.Cancel = true;
        AppWindow.Hide();
    }

    public void ShowFromTray()
    {
        if (!_queue.HasThreadAccess)
        {
            _queue.TryEnqueue(ShowFromTray);
            return;
        }
        AppWindow.Show();
        Activate();
    }

    public void StartMinimized()
    {
        AppWindow.Hide();
    }

    public void ExitApplication()
    {
        _allowClose = true;
        _tray?.Dispose();
        _tray = null;
        Close();
    }

    private void Startup_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressSettingEvents)
        {
            return;
        }
        StartupManager.SetEnabled(StartupSwitch.IsOn);
        ShowApplyInfo(InfoBarSeverity.Success, "已保存",
            StartupSwitch.IsOn
                ? "下次登录 Windows 时将自动启动并最小化到系统托盘。"
                : "已取消开机自动启动。",
            autoClose: true);
    }

    private void ReadControlsIntoDeviceSettings()
    {
        _currentDeviceSettings.PreferredCodec = CodecCombo.SelectedIndex switch
        {
            1 => "sbc",
            2 => "ldac",
            3 => "lhdc",
            _ => "auto",
        };
        _currentDeviceSettings.LdacQuality = QualityCombo.SelectedIndex switch
        {
            1 => "sq",
            2 => "mq",
            3 => "abr",
            _ => "hq",
        };
        _currentDeviceSettings.LhdcQuality = LhdcQualityCombo.SelectedIndex switch
        {
            1 => "400",
            2 => "500",
            3 => "900",
            4 => "1000",
            _ => "auto",
        };
        _currentDeviceSettings.TestTone = TestToneSwitch.IsOn;
    }

    private static EadConfigData BuildConfigData(DeviceSettings settings) => new()
    {
        PreferredCodec = settings.PreferredCodecValue,
        LdacEqmid = settings.LdacEqmidValue,
        LhdcQuality = settings.LhdcQualityValue,
        TestTone = settings.TestTone ? 1u : 0u,
    };

    private static void ApplyConfigResult(DeviceSettings settings, EadConfigData result)
    {
        settings.PreferredCodec = result.PreferredCodec switch
        {
            1 => "sbc",
            2 => "ldac",
            3 => "lhdc",
            _ => "auto",
        };
        settings.LdacQuality = result.LdacEqmid switch
        {
            1 => "sq",
            2 => "mq",
            3 => "abr",
            _ => "hq",
        };
        settings.LhdcQuality = result.LhdcQuality switch
        {
            1 => "400",
            2 => "500",
            3 => "900",
            4 => "1000",
            _ => "auto",
        };
        settings.TestTone = result.TestTone != 0;
    }

    private Brush ResBrush(string key, Windows.UI.Color lightFallback, Windows.UI.Color darkFallback)
    {
        try
        {
            if (Application.Current.Resources[key] is Brush brush)
            {
                return brush;
            }
        }
        catch
        {
            // Fall through to the explicit theme-aware fallback.
        }
        return new SolidColorBrush(RootGrid.ActualTheme == ElementTheme.Dark ? darkFallback : lightFallback);
    }

    private Brush SuccessBrush() => ResBrush("SystemFillColorSuccessBrush",
        Windows.UI.Color.FromArgb(255, 0x0F, 0x7B, 0x0F),
        Windows.UI.Color.FromArgb(255, 0x6C, 0xCB, 0x5F));

    private Brush SuccessBackgroundBrush() => ResBrush("SystemFillColorSuccessBackgroundBrush",
        Windows.UI.Color.FromArgb(255, 0xDF, 0xF6, 0xDD),
        Windows.UI.Color.FromArgb(255, 0x39, 0x3D, 0x1B));

    private Brush NeutralBrush() => ResBrush("SystemFillColorNeutralBrush",
        Windows.UI.Color.FromArgb(255, 0x61, 0x61, 0x61),
        Windows.UI.Color.FromArgb(255, 0xA0, 0xA0, 0xA0));

    private Brush NeutralBackgroundBrush() => ResBrush("SystemFillColorNeutralBackgroundBrush",
        Windows.UI.Color.FromArgb(255, 0xF0, 0xF0, 0xF0),
        Windows.UI.Color.FromArgb(255, 0x2D, 0x2D, 0x2D));

    private Brush CriticalBrush() => ResBrush("SystemFillColorCriticalBrush",
        Windows.UI.Color.FromArgb(255, 0xC4, 0x2B, 0x1C),
        Windows.UI.Color.FromArgb(255, 0xFF, 0x99, 0xA4));

    private void SetConnectionState(bool connected, string? error)
    {
        if (connected)
        {
            DeviceCombo.IsEnabled = true;
            DeviceCombo.PlaceholderText = "选择控制设备";
            DeviceEntry? active = _devices.FirstOrDefault(d => d.Key == _activeDeviceKey);
            string tooltip = active != null
                ? $"当前控制设备：{active.Display}\n路径：{active.Path}"
                : $"当前控制设备：{_activeCtlPath ?? EadNative.DevicePath}";
            ToolTipService.SetToolTip(DeviceCombo, tooltip);
        }
        else
        {
            DeviceCombo.IsEnabled = false;
            DeviceCombo.PlaceholderText = "未连接驱动控制设备";
            ToolTipService.SetToolTip(DeviceCombo, error != null
                ? $"驱动控制设备错误：{error}"
                : "等待驱动控制设备出现");
        }
    }

    private void RebuildDeviceCombo(List<DeviceEntry> entries)
    {
        _suppressSettingEvents = true;
        DeviceCombo.Items.Clear();
        ComboBoxItem? selected = null;
        foreach (DeviceEntry entry in entries)
        {
            var item = new ComboBoxItem { Content = entry.Display, Tag = entry.Key };
            DeviceCombo.Items.Add(item);
            if (entry.Key == _activeDeviceKey)
            {
                selected = item;
            }
        }
        if (DeviceCombo.Items.Count == 0)
        {
            DeviceCombo.SelectedItem = null;
            DeviceCombo.PlaceholderText = "未找到驱动控制设备";
        }
        else
        {
            DeviceCombo.SelectedItem = selected ?? DeviceCombo.Items[0];
            DeviceCombo.PlaceholderText = "选择控制设备";
        }
        _suppressSettingEvents = false;
    }

    private void ClearDeviceCombo(string placeholder)
    {
        _suppressSettingEvents = true;
        DeviceCombo.Items.Clear();
        DeviceCombo.SelectedItem = null;
        DeviceCombo.PlaceholderText = placeholder;
        _suppressSettingEvents = false;
    }

    private void SyncDeviceComboSelection(string key)
    {
        _suppressSettingEvents = true;
        if (DeviceCombo.SelectedItem is ComboBoxItem current &&
            (string?)current.Tag == key)
        {
            _suppressSettingEvents = false;
            return;
        }
        foreach (object item in DeviceCombo.Items)
        {
            if (item is ComboBoxItem ci && (string?)ci.Tag == key)
            {
                DeviceCombo.SelectedItem = ci;
                break;
            }
        }
        _suppressSettingEvents = false;
    }

    private void SelectDevice(DeviceEntry entry)
    {
        bool changed = entry.Key != _activeDeviceKey;
        _activeDeviceKey = entry.Key;
        _activeCtlPath = entry.Path;
        _settings.LastDeviceKey = entry.Key;
        _settings.Save();
        if (changed)
        {
            LoadSettingsIntoControls(_settings.GetDeviceSettings(entry.Key));
        }
    }

    private void Poll()
    {
        try
        {
            List<string> paths = EadNative.EnumerateDevicePaths();
            if (paths.Count == 0)
            {
                throw new InvalidOperationException("未找到驱动控制设备");
            }

            var entries = new List<DeviceEntry>();
            Exception? lastPathError = null;
            foreach (string path in paths)
            {
                try
                {
                    EadDeviceInfo info;
                    try
                    {
                        info = EadNative.GetDeviceInfo(path);
                    }
                    catch
                    {
                        info = new EadDeviceInfo { Name = "" };
                    }
                    EadStatusData status = EadNative.GetStatus(path);
                    string key = (info.AddressLow != 0 || info.AddressHigh != 0)
                        ? $"{info.AddressHigh:X4}{info.AddressLow:X8}"
                        : path;
                    entries.Add(new DeviceEntry
                    {
                        Path = path,
                        Info = info,
                        Status = status,
                        Key = key,
                        Display = DeviceDisplay(info, path),
                    });
                }
                catch (Exception ex)
                {
                    // The device may have gone away between enumeration and the
                    // query; skip it and keep the remaining adapters.  Remember
                    // the error so a version/ABI mismatch is visible instead of
                    // looking like "no driver installed".
                    lastPathError = ex;
                }
            }
            if (entries.Count == 0)
            {
                throw new InvalidOperationException(
                    lastPathError != null
                        ? $"控制设备无法读取：{lastPathError.Message}"
                        : "未找到驱动控制设备");
            }
            _devices = entries;

            string signature = string.Join("|", entries.Select(e => e.Key + ":" + e.Display));
            if (signature != _deviceListSignature)
            {
                _deviceListSignature = signature;
                RebuildDeviceCombo(entries);
            }

            DeviceEntry? active = entries.FirstOrDefault(e => e.Key == _activeDeviceKey);
            if (active == null)
            {
                DeviceEntry chosen = entries.FirstOrDefault(e => e.Status.PumpConfigured != 0)
                                     ?? entries.FirstOrDefault(e => e.Status.Streaming != 0)
                                     ?? entries.OrderByDescending(e => e.Status.Attempts).First();
                SelectDevice(chosen);
                active = chosen;
            }
            _activeCtlPath = active.Path;
            SyncDeviceComboSelection(active.Key);

            if (!_connected)
            {
                _connected = true;
                if (ApplyInfoBar.Title == "驱动未连接")
                {
                    ApplyInfoBar.IsOpen = false;
                }
            }

            // Push each device's own saved settings once per (device, control
            // path) pair.  A driver restart/re-enumeration creates a new path
            // or clears the connection state, which re-pushes automatically.
            bool activePushed = false;
            foreach (DeviceEntry entry in entries)
            {
                string token = entry.Key + "@" + entry.Path;
                if (_pushedDeviceTokens.Contains(token))
                {
                    continue;
                }
                try
                {
                    DeviceSettings ds = entry.Key == _activeDeviceKey
                        ? _currentDeviceSettings
                        : _settings.GetDeviceSettings(entry.Key);
                    EadConfigData result = EadNative.SetConfig(BuildConfigData(ds), entry.Path);
                    ApplyConfigResult(ds, result);
                    if (entry.Key != _activeDeviceKey)
                    {
                        _settings.SetDeviceSettings(entry.Key, ds);
                    }
                    _pushedDeviceTokens.Add(token);
                    if (entry.Key == _activeDeviceKey)
                    {
                        activePushed = true;
                    }
                }
                catch
                {
                    // Try again next poll; the device may be mid-restart.
                }
            }
            if (activePushed)
            {
                try
                {
                    active.Status = EadNative.GetStatus(active.Path);
                }
                catch
                {
                    // Keep the status we already read.
                }
            }

            SetConnectionState(true, null);
            UpdateStatus(active.Status);
        }
        catch (Exception ex)
        {
            _connected = false;
            _activeCtlPath = null;
            _pushedDeviceTokens.Clear();
            _deviceListSignature = "";
            _devices.Clear();
            ClearDeviceCombo("未连接驱动控制设备");
            SetConnectionState(false, ex.Message);
            ClearDynamicValues(ex.Message);
        }
    }

    private void DeviceCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressSettingEvents)
        {
            return;
        }
        if (DeviceCombo.SelectedItem is ComboBoxItem item &&
            item.Tag is string key &&
            key != _activeDeviceKey)
        {
            DeviceEntry? entry = _devices.FirstOrDefault(d => d.Key == key);
            if (entry != null)
            {
                SelectDevice(entry);
                Poll();
            }
        }
    }

    private void Settings_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressSettingEvents)
        {
            return;
        }
        OnSettingsChanged();
    }

    private void Settings_Toggled(object sender, RoutedEventArgs e)
    {
        if (_suppressSettingEvents)
        {
            return;
        }
        OnSettingsChanged();
    }

    private void OnSettingsChanged()
    {
        ReadControlsIntoDeviceSettings();
        if (string.IsNullOrEmpty(_activeDeviceKey))
        {
            // No control device yet: keep the legacy fallback in sync so the
            // next connection uses these choices.
            _settings.PreferredCodec = _currentDeviceSettings.PreferredCodec;
            _settings.LdacQuality = _currentDeviceSettings.LdacQuality;
            _settings.LhdcQuality = _currentDeviceSettings.LhdcQuality;
            _settings.TestTone = _currentDeviceSettings.TestTone;
            _settings.Save();
            ShowApplyInfo(InfoBarSeverity.Warning, "驱动未连接",
                "设置已保存到本地；驱动控制设备可用后会自动下发。", autoClose: false);
            return;
        }

        _settings.LastDeviceKey = _activeDeviceKey;
        _settings.SetDeviceSettings(_activeDeviceKey, _currentDeviceSettings);

        if (!_connected || string.IsNullOrEmpty(_activeCtlPath))
        {
            ShowApplyInfo(InfoBarSeverity.Warning, "驱动未连接",
                "设置已保存到本地；驱动控制设备可用后会自动下发。", autoClose: false);
            return;
        }

        if (TryPushDeviceSettings(_activeCtlPath, _currentDeviceSettings, out string message))
        {
            _settings.SetDeviceSettings(_activeDeviceKey, _currentDeviceSettings);
            if (CodecCombo.SelectedIndex == 1)
            {
                ShowApplyInfo(InfoBarSeverity.Warning, "设置已应用（注意）",
                    message + "；仅 SBC 只支持 44.1/48 kHz，若 Windows 格式为 96000/192000 Hz 将无法建立流，请同时修改 Windows 声音格式。",
                    autoClose: false);
            }
            else
            {
                ShowApplyInfo(InfoBarSeverity.Success, "设置已应用", message, autoClose: true);
            }
            Poll();
        }
        else
        {
            ShowApplyInfo(InfoBarSeverity.Error, "应用失败", message, autoClose: false);
        }
    }

    private bool TryPushDeviceSettings(string path, DeviceSettings settings, out string message)
    {
        try
        {
            EadConfigData result = EadNative.SetConfig(BuildConfigData(settings), path);
            ApplyConfigResult(settings, result);
            message = $"首选编码器：{PreferredName(result.PreferredCodec)}；LDAC 质量：{QualityName(result.LdacEqmid)}；LHDC 质量：{LhdcQualityConfigName(result.LhdcQuality)}；测试音：{(result.TestTone != 0 ? "开" : "关")}";
            return true;
        }
        catch (Exception ex)
        {
            message = ex.Message;
            return false;
        }
    }

    private void ShowApplyInfo(InfoBarSeverity severity, string title, string message, bool autoClose)
    {
        ApplyInfoBar.Severity = severity;
        ApplyInfoBar.Title = title;
        ApplyInfoBar.Message = message;
        ApplyInfoBar.IsOpen = true;
        _infoTimer.Stop();
        if (autoClose)
        {
            _infoTimer.Start();
        }
    }

    private void UpdateStatus(EadStatusData st)
    {
        bool streamOpen = st.Streaming != 0;
        // Streaming only says the AVDTP stream is started; it stays open for
        // five minutes after playback stops.  The pump snapshot distinguishes
        // an idle established stream from audio actually being encoded.
        bool active = streamOpen && st.PumpConfigured != 0;
        StreamValue.Text = active ? "传输中" : streamOpen ? "流已建立" : "空闲";
        StreamDot.Fill = active ? SuccessBrush() : NeutralBrush();
        StreamBadge.Background = active ? SuccessBackgroundBrush() : NeutralBackgroundBrush();

        // Link-stress detector: a long send (transport throttling) or any
        // dropped/resynced frame while audio is flowing means the current
        // codec bitrate is above what this Bluetooth link can sustain.
        string stressKey = (_activeCtlPath ?? "") + "|" + st.Attempts;
        if (stressKey != _stressKey)
        {
            _stressKey = stressKey;
            _wasActive = false;
            _lastResyncs = st.Resyncs;
            _lastFailedPackets = st.PacketsFailed;
            _stressUntil = DateTime.MinValue;
            _stressMessage = "";
        }
        // Frames/Resyncs are cumulative across streams, so the pump's first
        // read-position resync when playback starts can look like a new
        // counter increment even though the frame counter is already large.
        // Re-baseline whenever the pump transitions idle -> active.
        if (active && !_wasActive)
        {
            _wasActive = true;
            _activeSince = DateTime.UtcNow;
            _lastResyncs = st.Resyncs;
            _lastFailedPackets = st.PacketsFailed;
            _stressUntil = DateTime.MinValue;
            _stressMessage = "";
        }
        else if (!active)
        {
            _wasActive = false;
        }
        uint resyncDelta = st.Resyncs >= _lastResyncs ? st.Resyncs - _lastResyncs : 0;
        uint failDelta = st.PacketsFailed >= _lastFailedPackets
            ? st.PacketsFailed - _lastFailedPackets : 0;
        _lastResyncs = st.Resyncs;
        _lastFailedPackets = st.PacketsFailed;
        // The pump's first read-position resync can arrive a poll or two
        // after it starts encoding; ignore a single resync near the start.
        bool startupWindow = (DateTime.UtcNow - _activeSince) < TimeSpan.FromSeconds(2);
        bool startupResyncOnly = resyncDelta == 1 &&
                                 (st.Frames <= 2000 || startupWindow);
        if (active && (st.SendMaxUs >= 5000 || failDelta > 0 ||
                       (resyncDelta > 0 && !startupResyncOnly && !startupWindow)))
        {
            var parts = new List<string>();
            if (st.SendMaxUs != 0)
            {
                parts.Add($"发送耗时峰值 {(st.SendMaxUs / 1000.0).ToString("0.0", CultureInfo.InvariantCulture)} ms");
            }
            if (resyncDelta > 0) parts.Add($"Resync +{resyncDelta}");
            if (failDelta > 0) parts.Add($"丢包 +{failDelta}");
            _stressMessage = "检测到蓝牙链路拥塞（" + string.Join("，", parts) +
                "）：可能出现细碎杂音或断续。建议把 LHDC 质量改为自动/500 kbps，或把 LDAC 质量改为 ABR/SQ。";
            _stressUntil = DateTime.UtcNow.AddSeconds(4);
        }

        NegotiatedCodecValue.Text = CodecName(st.NegotiatedCodec);

        uint dispRate = st.StreamRate != 0 ? st.StreamRate : st.SampleRate;
        uint dispChannels = st.StreamRate != 0 ? st.StreamChannels : st.Channels;
        uint dispBits = st.StreamRate != 0 ? st.StreamBits : st.BitsPerSample;

        if (dispRate != 0)
        {
            string bits = dispBits != 0 ? $" / {dispBits} bit" : "";
            SampleRateValue.Text = $"{dispRate} Hz / {dispChannels} 声道{bits}";
        }
        else
        {
            SampleRateValue.Text = "—";
        }

        string rateText = st.SampleRate != 0
            ? (st.SampleRate / 1000.0).ToString("0.#", CultureInfo.InvariantCulture) + " kHz"
            : "";
        // While the pump is idle the encoder codec is 0, but the established
        // stream still has a negotiated codec/rate; show that instead of "—".
        uint dispCodec = st.EncoderCodec != 0 ? st.EncoderCodec : st.NegotiatedCodec;
        if (dispCodec == 1)
        {
            CodecFormatValue.Text = st.BitrateKbps != 0
                ? $"SBC · {rateText} · 16-bit 编码（PCM {st.BitsPerSample}-bit 输入已转换）· {st.BitrateKbps} kbps"
                : "—";
        }
        else if (dispCodec == 2)
        {
            CodecFormatValue.Text = st.BitrateKbps != 0
                ? $"LDAC · {rateText} · PCM {st.BitsPerSample}-bit 输入 · {st.BitrateKbps} kbps"
                : "—";
        }
        else if (dispCodec == 3)
        {
            CodecFormatValue.Text = st.BitrateKbps != 0
                ? $"LHDC V5 · {rateText} · PCM {st.BitsPerSample}-bit 输入 · {st.BitrateKbps} kbps"
                : "—";
        }
        else
        {
            CodecFormatValue.Text = "—";
        }
        LdacQualityValue.Text = st.EncoderCodec == 2
            ? (st.LdacEqmidConfig == 3
                   ? $"{QualityName(st.LdacEqmidInUse)}（ABR 自动）"
                   : $"{QualityName(st.LdacEqmidInUse)}")
            : st.EncoderCodec == 3
                ? (st.LhdcQualityConfig == 0
                       ? $"{LhdcQualityName(st.LhdcQualityInUse)}（自动）"
                       : LhdcQualityName(st.LhdcQualityInUse))
                : "—";

        if (st.ConfigStatus == 0)
        {
            ConfigStatusValue.Text = "正常";
            ConfigStatusValue.ClearValue(TextBlock.ForegroundProperty);
        }
        else
        {
            ConfigStatusValue.Text = $"失败（0x{st.ConfigStatus.ToString("X8", CultureInfo.InvariantCulture)}）";
            ConfigStatusValue.Foreground = CriticalBrush();
        }

        DriverConfigValue.Text =
            $"首选编码器：{PreferredName(st.PreferredCodec)}；LDAC 质量：{QualityName(st.LdacEqmidConfig)}；LHDC 质量：{LhdcQualityConfigName(st.LhdcQualityConfig)}；测试音：{(st.TestTone != 0 ? "开" : "关")}";
        SupportedRatesValue.Text =
            SinkSupportedRates(st.SinkSbcRateMask, st.SinkLdacRateMask, st.SinkLhdcRateMask);

        bool ldacHighRate = active && st.EncoderCodec == 2 && st.SampleRate > 48000;
        bool ldacHighRateAbr = ldacHighRate && st.LdacEqmidConfig == 3;
        bool ldacDeferredManual = ldacHighRate && st.LdacEqmidConfig != 3 &&
                                  st.LdacEqmidConfig != st.LdacEqmidInUse;

        string resample = (st.StreamRate != 0 && st.SampleRate != 0 &&
                           st.StreamRate != st.SampleRate &&
                           st.StreamRate > st.SampleRate &&
                           st.StreamRate % st.SampleRate == 0)
            ? $"（PCM {st.StreamRate} Hz 按 {st.StreamRate / st.SampleRate}:1 抽取到 {st.SampleRate} Hz）"
            : "";
        string delay = st.SinkDelayTenthMs != 0
            ? $" 耳机报告延迟约 {(st.SinkDelayTenthMs / 10.0).ToString("0.0", CultureInfo.InvariantCulture)} ms。"
            : "";
        uint pcmRate = st.StreamRate != 0 ? st.StreamRate : st.SampleRate;

        if (!streamOpen && st.StreamRate != 0 && st.Attempts > 0 &&
            st.ConfigStatus != 0)
        {
            SetStreamHint(InfoBarSeverity.Error,
                $"当前 PCM 格式 {st.StreamRate} Hz / {st.StreamBits} bit 与耳机未能协商出可用编码器（LHDC 最高 192 kHz，LDAC 最高 96 kHz，SBC 仅 44.1/48 kHz 编码；高采样率 PCM 会按整数抽取到编码采样率）。");
        }
        else if (!streamOpen)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                "当前没有活动的 AVDTP 流：播放任意音频时会自动建立流并协商编码器。");
        }
        else if (!active)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                "AVDTP 流已建立，编码器当前空闲：开始播放音频后会自动编码并发送。");
        }
        else if (DateTime.UtcNow < _stressUntil)
        {
            SetStreamHint(InfoBarSeverity.Warning, _stressMessage);
        }
        else if (ldacHighRateAbr)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                $"当前 {rateText} LDAC 流处于 ABR：高于 48 kHz 时保持 HQ（{st.BitrateKbps} kbps），不在播放中切换质量档。{delay}");
        }
        else if (ldacDeferredManual)
        {
            SetStreamHint(InfoBarSeverity.Warning,
                $"当前采样率高于 48 kHz：LDAC 质量设置 {QualityName(st.LdacEqmidConfig)} 将在下一次建立流时生效，当前仍为 {QualityName(st.LdacEqmidInUse)}。{delay}");
        }
        else if (st.NegotiatedCodec == 2)
        {
            SetStreamHint(InfoBarSeverity.Success,
                $"LDAC 流正在传输：PCM 输入 {st.BitsPerSample} bit / {pcmRate} Hz{resample}，LDAC 编码按该位深工作。{delay}");
        }
        else if (st.NegotiatedCodec == 3)
        {
            SetStreamHint(InfoBarSeverity.Success,
                $"LHDC V5 流正在传输：PCM 输入 {st.BitsPerSample} bit / {pcmRate} Hz{resample}，编码器按协商位深转换后发送。{delay}");
        }
        else if (st.NegotiatedCodec == 1)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                $"SBC 流正在传输：PCM 输入 {st.BitsPerSample} bit / {pcmRate} Hz{resample}，SBC 编码固定 16 bit（驱动内已转换）。{delay}");
        }
        else
        {
            SetStreamHint(InfoBarSeverity.Informational, "流正在协商或尚未配置编码器。");
        }

        FpsValue.Text = st.FramesPerSec != 0 ? $"{st.FramesPerSec} 帧/秒" : "—";
        LagValue.Text = active ? $"{st.MaxLagMs} ms" : "—";
        ResyncValue.Text = st.Resyncs.ToString(CultureInfo.InvariantCulture);
        WakesValue.Text = st.WakesPerSec != 0 ? $"{st.WakesPerSec} 次" : "—";
        SendMaxValue.Text = st.SendMaxUs != 0 ? $"{st.SendMaxUs} µs" : "—";
        SendAvgValue.Text = st.SendAvgUs != 0 ? $"{st.SendAvgUs} µs" : "—";
        FramesValue.Text = st.Frames.ToString(CultureInfo.InvariantCulture);
        PacketsValue.Text = $"{st.PacketsSent} / {st.PacketsFailed}";
        AttemptsValue.Text = st.Attempts.ToString(CultureInfo.InvariantCulture);
    }

    private void SetStreamHint(InfoBarSeverity severity, string message)
    {
        StreamHintBar.Severity = severity;
        StreamHintBar.Message = message;
        StreamHintBar.IsOpen = true;
    }

    private void ClearDynamicValues(string? error = null)
    {
        StreamValue.Text = "—";
        StreamDot.Fill = NeutralBrush();
        StreamBadge.Background = NeutralBackgroundBrush();
        NegotiatedCodecValue.Text = "—";
        SampleRateValue.Text = "—";
        CodecFormatValue.Text = "—";
        LdacQualityValue.Text = "—";
        ConfigStatusValue.Text = "—";
        ConfigStatusValue.ClearValue(TextBlock.ForegroundProperty);
        DriverConfigValue.Text = "—";
        SupportedRatesValue.Text = "—";
        if (error != null && error != "未找到驱动控制设备")
        {
            SetStreamHint(InfoBarSeverity.Warning,
                $"驱动控制设备存在但无法通信：{error}。请确认应用与驱动版本匹配（驱动 0.1.0.24 及以上）；必要时重启应用。");
        }
        else
        {
            SetStreamHint(InfoBarSeverity.Informational,
                "等待驱动控制设备出现（Enhanced A2DP Driver 0.1.0.24 及以上）。");
        }
        FpsValue.Text = "—";
        LagValue.Text = "—";
        ResyncValue.Text = "—";
        WakesValue.Text = "—";
        SendMaxValue.Text = "—";
        SendAvgValue.Text = "—";
        FramesValue.Text = "—";
        PacketsValue.Text = "—";
        AttemptsValue.Text = "—";
    }

    private void OpenSoundSettings_Click(object sender, RoutedEventArgs e)
    {
        try
        {
            Process.Start(new ProcessStartInfo("ms-settings:sound") { UseShellExecute = true });
        }
        catch
        {
            // The settings URI is best-effort; ignore failures.
        }
    }
}
