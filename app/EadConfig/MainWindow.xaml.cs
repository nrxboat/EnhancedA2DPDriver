using System.Diagnostics;
using System.Globalization;
using System.IO;
using Microsoft.UI.Composition.SystemBackdrops;
using Microsoft.UI.Dispatching;
using Microsoft.UI.Windowing;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Windows.Graphics;

namespace EadConfig;

public sealed partial class MainWindow : Window
{
    private readonly AppSettings _settings;
    private readonly DispatcherQueueTimer _timer;
    private readonly DispatcherQueueTimer _infoTimer;
    private bool _connected;
    private bool _pushedInitial;
    private bool _suppressSettingEvents;
    private bool _windowSized;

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
        _suppressSettingEvents = true;
        CodecCombo.SelectedIndex = (int)_settings.PreferredCodecValue;
        QualityCombo.SelectedIndex = (int)_settings.LdacEqmidValue;
        LhdcQualityCombo.SelectedIndex = (int)_settings.LhdcQualityValue;
        TestToneSwitch.IsOn = _settings.TestTone;
        _suppressSettingEvents = false;

        DispatcherQueue queue = DispatcherQueue.GetForCurrentThread();
        _timer = queue.CreateTimer();
        _timer.Interval = TimeSpan.FromMilliseconds(1000);
        _timer.Tick += (_, _) => Poll();
        _timer.Start();

        _infoTimer = queue.CreateTimer();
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
        _ => "AUTO（自动）",
    };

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
        _ => "自动（LDAC → LHDC → SBC）",
    };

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
            ConnectionDot.Fill = SuccessBrush();
            DeviceStatusText.Text = "已连接驱动控制设备";
            ToolTipService.SetToolTip(ConnectionPill, "控制设备：" + EadNative.DevicePath);
        }
        else
        {
            ConnectionDot.Fill = CriticalBrush();
            DeviceStatusText.Text = "未连接驱动控制设备";
            ToolTipService.SetToolTip(ConnectionPill, error != null
                ? $"{EadNative.DevicePath}：{error}"
                : "等待驱动控制设备出现");
        }
    }

    private void Poll()
    {
        try
        {
            EadStatusData st = EadNative.GetStatus();

            if (!_connected)
            {
                _connected = true;
                SetConnectionState(true, null);
                if (!_pushedInitial)
                {
                    _pushedInitial = true;
                    // Push the persisted choices once the driver is reachable.
                    TryPushSettings(out _);
                    if (ApplyInfoBar.Title == "驱动未连接")
                    {
                        ApplyInfoBar.IsOpen = false;
                    }
                    st = EadNative.GetStatus();
                }
            }

            UpdateStatus(st);
        }
        catch (Exception ex)
        {
            _connected = false;
            _pushedInitial = false;
            SetConnectionState(false, ex.Message);
            ClearDynamicValues();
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
        _settings.PreferredCodec = CodecCombo.SelectedIndex switch
        {
            1 => "sbc",
            2 => "ldac",
            3 => "lhdc",
            _ => "auto",
        };
        _settings.LdacQuality = QualityCombo.SelectedIndex switch
        {
            1 => "sq",
            2 => "mq",
            3 => "abr",
            _ => "hq",
        };
        _settings.LhdcQuality = LhdcQualityCombo.SelectedIndex switch
        {
            1 => "400",
            2 => "500",
            3 => "900",
            4 => "1000",
            _ => "auto",
        };
        _settings.TestTone = TestToneSwitch.IsOn;
        _settings.Save();

        if (!_connected)
        {
            _pushedInitial = false;
            ShowApplyInfo(InfoBarSeverity.Warning, "驱动未连接",
                "设置已保存到本地；驱动控制设备可用后会自动下发。", autoClose: false);
            return;
        }

        if (TryPushSettings(out string message))
        {
            _pushedInitial = true;
            if (CodecCombo.SelectedIndex == 1)
            {
                ShowApplyInfo(InfoBarSeverity.Warning, "设置已应用（注意）",
                    message + "；仅 SBC 只支持 44.1/48 kHz，若 Windows 格式为 96000 Hz 将无法建立流，请同时修改 Windows 声音格式。",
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
            _pushedInitial = false;
            ShowApplyInfo(InfoBarSeverity.Error, "应用失败", message, autoClose: false);
        }
    }

    private bool TryPushSettings(out string message)
    {
        try
        {
            EadConfigData cfg = new()
            {
                PreferredCodec = (uint)Math.Clamp(CodecCombo.SelectedIndex, 0, 3),
                LdacEqmid = (uint)Math.Clamp(QualityCombo.SelectedIndex, 0, 3),
                LhdcQuality = (uint)Math.Clamp(LhdcQualityCombo.SelectedIndex, 0, 4),
                TestTone = TestToneSwitch.IsOn ? 1u : 0u,
            };
            EadConfigData result = EadNative.SetConfig(cfg);

            _settings.PreferredCodec = result.PreferredCodec switch
            {
                1 => "sbc",
                2 => "ldac",
                3 => "lhdc",
                _ => "auto",
            };
            _settings.LdacQuality = result.LdacEqmid switch
            {
                1 => "sq",
                2 => "mq",
                3 => "abr",
                _ => "hq",
            };
            _settings.LhdcQuality = result.LhdcQuality switch
            {
                1 => "400",
                2 => "500",
                3 => "900",
                4 => "1000",
                _ => "auto",
            };
            _settings.TestTone = result.TestTone != 0;
            _settings.Save();

            message = $"首选编码器：{PreferredName(result.PreferredCodec)}；LDAC 质量：{QualityName(result.LdacEqmid)}；LHDC 质量：{LhdcQualityName(result.LhdcQuality)}；测试音：{(result.TestTone != 0 ? "开" : "关")}";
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
        bool streaming = st.Streaming != 0;
        StreamValue.Text = streaming ? "传输中" : "空闲";
        StreamDot.Fill = streaming ? SuccessBrush() : NeutralBrush();
        StreamBadge.Background = streaming ? SuccessBackgroundBrush() : NeutralBackgroundBrush();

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
        if (st.EncoderCodec == 1)
        {
            CodecFormatValue.Text = st.BitrateKbps != 0
                ? $"SBC · {rateText} · 16-bit 编码（PCM {st.BitsPerSample}-bit 输入已转换）· {st.BitrateKbps} kbps"
                : "—";
        }
        else if (st.EncoderCodec == 2)
        {
            CodecFormatValue.Text = st.BitrateKbps != 0
                ? $"LDAC · {rateText} · PCM {st.BitsPerSample}-bit 输入 · {st.BitrateKbps} kbps"
                : "—";
        }
        else if (st.EncoderCodec == 3)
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
                ? LhdcQualityName(st.LhdcQualityInUse)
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
            $"首选编码器：{PreferredName(st.PreferredCodec)}；LDAC 质量：{QualityName(st.LdacEqmidConfig)}；LHDC 质量：{LhdcQualityName(st.LhdcQualityConfig)}；测试音：{(st.TestTone != 0 ? "开" : "关")}";

        if (st.Streaming == 0 && st.PreferredCodec == 1 &&
            st.StreamRate != 0 && st.StreamRate != 44100 && st.StreamRate != 48000)
        {
            SetStreamHint(InfoBarSeverity.Warning,
                $"当前 Windows PCM 格式为 {st.StreamRate} Hz，但 SBC 仅支持 44100/48000 Hz，无法建立流；请把 Windows 声音格式改为 44100 或 48000 Hz，或把首选编码器切回“自动”/“仅 LDAC”/“仅 LHDC V5”。");
        }
        else if (st.Streaming == 0 && st.StreamRate != 0 && st.Attempts > 0 &&
                 st.ConfigStatus != 0)
        {
            SetStreamHint(InfoBarSeverity.Error,
                $"当前 PCM 格式 {st.StreamRate} Hz / {st.StreamBits} bit 与耳机未能协商出可用编码器（耳机可能不支持该采样率）；请改用 44100 / 48000 / 96000 Hz。");
        }
        else if (st.Streaming == 0)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                "当前没有活动的 AVDTP 流：播放任意音频时会自动建立流并协商编码器。");
        }
        else if (st.NegotiatedCodec == 2)
        {
            SetStreamHint(InfoBarSeverity.Success,
                $"LDAC 流正在传输：PCM 输入 {st.BitsPerSample} bit / {st.SampleRate} Hz，LDAC 编码按该位深工作。");
        }
        else if (st.NegotiatedCodec == 3)
        {
            SetStreamHint(InfoBarSeverity.Success,
                $"LHDC V5 流正在传输：PCM 输入 {st.BitsPerSample} bit / {st.SampleRate} Hz，编码器按协商位深转换后发送。");
        }
        else if (st.NegotiatedCodec == 1)
        {
            SetStreamHint(InfoBarSeverity.Informational,
                $"SBC 流正在传输：PCM 输入 {st.BitsPerSample} bit / {st.SampleRate} Hz，SBC 编码固定 16 bit（驱动内已转换）。");
        }
        else
        {
            SetStreamHint(InfoBarSeverity.Informational, "流正在协商或尚未配置编码器。");
        }

        FpsValue.Text = st.FramesPerSec != 0 ? $"{st.FramesPerSec} 帧/秒" : "—";
        LagValue.Text = streaming ? $"{st.MaxLagMs} ms" : "—";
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

    private void ClearDynamicValues()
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
        SetStreamHint(InfoBarSeverity.Informational,
            "等待驱动控制设备出现（Enhanced A2DP Driver 0.1.0.24 及以上）。");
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
