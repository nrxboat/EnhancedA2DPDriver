using System.Runtime.InteropServices;

namespace EadConfig;

/// <summary>
/// Minimal Win32 notification-area icon for the unpackaged WinUI 3 app.
/// Uses a dedicated message-only window for the tray callback and offers
/// "打开配置" / "退出".  Closing the main window hides it to the tray.
/// </summary>
internal sealed class TrayIcon : IDisposable
{
    private const uint WM_APP_TRAY = 0x8001;
    private const uint NIM_ADD = 0x00000000;
    private const uint NIM_DELETE = 0x00000002;
    private const uint NIF_MESSAGE = 0x00000001;
    private const uint NIF_ICON = 0x00000002;
    private const uint NIF_TIP = 0x00000004;
    private const uint WM_LBUTTONUP = 0x0202;
    private const uint WM_LBUTTONDBLCLK = 0x0203;
    private const uint WM_RBUTTONUP = 0x0205;
    private const uint MF_STRING = 0x00000000;
    private const uint MF_SEPARATOR = 0x00000800;
    private const uint TPM_RETURNCMD = 0x0100;
    private const uint TPM_RIGHTBUTTON = 0x0002;
    private const uint IMAGE_ICON = 1;
    private const uint LR_LOADFROMFILE = 0x00000010;
    private const int SM_CXSMICON = 49;
    private const int SM_CYSMICON = 50;
    private const uint IDI_APPLICATION = 32512;
    private static readonly IntPtr HWND_MESSAGE = new IntPtr(-3);

    private delegate IntPtr WNDPROC(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct WNDCLASSEXW
    {
        public uint cbSize;
        public uint style;
        public WNDPROC lpfnWndProc;
        public int cbClsExtra;
        public int cbWndExtra;
        public IntPtr hInstance;
        public IntPtr hIcon;
        public IntPtr hCursor;
        public IntPtr hbrBackground;
        public string? lpszMenuName;
        public string lpszClassName;
        public IntPtr hIconSm;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct NOTIFYICONDATAW
    {
        public uint cbSize;
        public IntPtr hWnd;
        public uint uID;
        public uint uFlags;
        public uint uCallbackMessage;
        public IntPtr hIcon;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)]
        public string szTip;
        public uint dwState;
        public uint dwStateMask;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 256)]
        public string szInfo;
        public uint uVersion;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 64)]
        public string szInfoTitle;
        public uint dwInfoFlags;
        public Guid guidItem;
        public IntPtr hBalloonIcon;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct POINT
    {
        public int X;
        public int Y;
    }

    [DllImport("shell32.dll", CharSet = CharSet.Unicode)]
    private static extern bool Shell_NotifyIconW(uint dwMessage,
                                                  ref NOTIFYICONDATAW lpData);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern ushort RegisterClassExW(ref WNDCLASSEXW wc);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool UnregisterClassW(string className, IntPtr hInstance);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateWindowExW(uint exStyle, string className,
                                                 string windowName, uint style,
                                                 int x, int y, int width, int height,
                                                 IntPtr parent, IntPtr menu,
                                                 IntPtr hInstance, IntPtr param);

    [DllImport("user32.dll")]
    private static extern bool DestroyWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern IntPtr DefWindowProcW(IntPtr hWnd, uint msg,
                                                IntPtr wParam, IntPtr lParam);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr GetModuleHandleW(string? moduleName);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr LoadImageW(IntPtr hInst, string name, uint type,
                                            int cx, int cy, uint flags);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr LoadIconW(IntPtr hInstance, IntPtr iconName);

    [DllImport("user32.dll")]
    private static extern bool DestroyIcon(IntPtr hIcon);

    [DllImport("user32.dll")]
    private static extern int GetSystemMetrics(int index);

    [DllImport("user32.dll")]
    private static extern IntPtr CreatePopupMenu();

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool AppendMenuW(IntPtr hMenu, uint flags, UIntPtr id,
                                           string? item);

    [DllImport("user32.dll")]
    private static extern bool DestroyMenu(IntPtr hMenu);

    [DllImport("user32.dll")]
    private static extern bool GetCursorPos(out POINT point);

    [DllImport("user32.dll")]
    private static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    private static extern uint TrackPopupMenuEx(IntPtr hMenu, uint flags,
                                                int x, int y, IntPtr hWnd,
                                                IntPtr tpm);

    [DllImport("user32.dll")]
    private static extern bool PostMessageW(IntPtr hWnd, uint msg,
                                            IntPtr wParam, IntPtr lParam);

    private static TrayIcon? s_active;
    private const string ClassName = "EadConfigTrayWindow";

    private readonly IntPtr _ownerHwnd;
    private readonly Action _show;
    private readonly Action _exit;
    private readonly WNDPROC _wndProc;
    private IntPtr _hwnd;
    private IntPtr _icon;
    private bool _iconOwned;
    private bool _added;
    private bool _disposed;

    public TrayIcon(IntPtr ownerHwnd, Action show, Action exit)
    {
        _ownerHwnd = ownerHwnd;
        _show = show;
        _exit = exit;
        _wndProc = WndProc;

        string iconPath = Path.Combine(AppContext.BaseDirectory, "Assets", "EadConfig.ico");
        int cx = Math.Max(16, GetSystemMetrics(SM_CXSMICON));
        int cy = Math.Max(16, GetSystemMetrics(SM_CYSMICON));
        if (File.Exists(iconPath))
        {
            _icon = LoadImageW(IntPtr.Zero, iconPath, IMAGE_ICON, cx, cy, LR_LOADFROMFILE);
            _iconOwned = _icon != IntPtr.Zero;
        }
        if (_icon == IntPtr.Zero)
        {
            _icon = LoadIconW(IntPtr.Zero, new IntPtr((int)IDI_APPLICATION));
        }

        IntPtr hInstance = GetModuleHandleW(null);
        var wc = new WNDCLASSEXW
        {
            cbSize = (uint)Marshal.SizeOf<WNDCLASSEXW>(),
            lpfnWndProc = _wndProc,
            hInstance = hInstance,
            lpszClassName = ClassName,
        };
        RegisterClassExW(ref wc);
        _hwnd = CreateWindowExW(0, ClassName, "EadConfigTray", 0,
                                0, 0, 0, 0, HWND_MESSAGE, IntPtr.Zero,
                                hInstance, IntPtr.Zero);
        if (_hwnd != IntPtr.Zero)
        {
            s_active = this;
            AddIcon();
        }
    }

    private NOTIFYICONDATAW MakeData()
    {
        return new NOTIFYICONDATAW
        {
            cbSize = (uint)Marshal.SizeOf<NOTIFYICONDATAW>(),
            hWnd = _hwnd,
            uID = 1,
            uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP,
            uCallbackMessage = WM_APP_TRAY,
            hIcon = _icon,
            szTip = "Enhanced A2DP Driver 配置",
            szInfo = "",
            szInfoTitle = "",
        };
    }

    private void AddIcon()
    {
        if (_added || _hwnd == IntPtr.Zero)
        {
            return;
        }
        NOTIFYICONDATAW data = MakeData();
        _added = Shell_NotifyIconW(NIM_ADD, ref data);
    }

    private IntPtr WndProc(IntPtr hWnd, uint msg, IntPtr wParam, IntPtr lParam)
    {
        if (msg == WM_APP_TRAY)
        {
            uint evt = (uint)(lParam.ToInt64() & 0xFFFF);
            if (evt == WM_LBUTTONUP || evt == WM_LBUTTONDBLCLK)
            {
                _show();
                return IntPtr.Zero;
            }
            if (evt == WM_RBUTTONUP)
            {
                ShowMenu();
                return IntPtr.Zero;
            }
        }
        return DefWindowProcW(hWnd, msg, wParam, lParam);
    }

    private void ShowMenu()
    {
        IntPtr menu = CreatePopupMenu();
        if (menu == IntPtr.Zero)
        {
            return;
        }
        AppendMenuW(menu, MF_STRING, new UIntPtr(1), "打开配置");
        AppendMenuW(menu, MF_SEPARATOR, UIntPtr.Zero, null);
        AppendMenuW(menu, MF_STRING, new UIntPtr(2), "退出");
        GetCursorPos(out POINT pt);
        SetForegroundWindow(_ownerHwnd);
        uint cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON,
                                    pt.X, pt.Y, _hwnd, IntPtr.Zero);
        PostMessageW(_hwnd, 0, IntPtr.Zero, IntPtr.Zero);
        DestroyMenu(menu);
        if (cmd == 1)
        {
            _show();
        }
        else if (cmd == 2)
        {
            _exit();
        }
    }

    public void Dispose()
    {
        if (_disposed)
        {
            return;
        }
        _disposed = true;
        if (_added && _hwnd != IntPtr.Zero)
        {
            NOTIFYICONDATAW data = MakeData();
            Shell_NotifyIconW(NIM_DELETE, ref data);
            _added = false;
        }
        if (_hwnd != IntPtr.Zero)
        {
            DestroyWindow(_hwnd);
            _hwnd = IntPtr.Zero;
        }
        if (ReferenceEquals(s_active, this))
        {
            s_active = null;
        }
        UnregisterClassW(ClassName, GetModuleHandleW(null));
        if (_iconOwned && _icon != IntPtr.Zero)
        {
            DestroyIcon(_icon);
            _icon = IntPtr.Zero;
            _iconOwned = false;
        }
    }
}
