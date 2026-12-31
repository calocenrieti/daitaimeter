using System.Runtime.InteropServices;
using Windows.Graphics;

namespace DaitaiMeter.Services;

/// <summary>
/// FF14 のウィンドウの上に透明な選択用の窓を重ね、バトルログの範囲をマウスで決めさせる。
/// </summary>
/// <remarks>
/// ドラッグでも 2 点クリックでも選べる。Esc か右クリックで取り消す。
/// 窓は 2 枚使う。入力用の窓は <c>LWA_ALPHA</c> を 1 にしてほぼ見えなくし、マウスだけを受ける。
/// 選択枠の窓は <c>LWA_COLORKEY</c> でマゼンタを抜き、黄色の範囲を半透明で表示する。
/// 1 枚で済ませようとすると、色キーで抜いた部分はクリックも透過してしまうのでマウスを受けられない。
/// 重ねた窓のクライアント座標は FF14 のクライアント座標と一致するので、変換は要らない。
/// </remarks>
internal static class RegionPicker
{
    private const string ClassName = "DaitaiMeterRegionPicker";
    private const string BandClassName = "DaitaiMeterRegionPickerBand";
    private const int ColorKey = 0x00FF00FF;     // RGB(255, 0, 255)
    private const int SelectionColor = 0x0000FFFF; // RGB(255, 255, 0)
    private const byte SelectionAlpha = 150;
    private const int MinSize = 8;
    private const int BandMargin = 3;

    private const uint WsPopup = 0x80000000;
    private const uint WsVisible = 0x10000000;
    private const int WsExLayered = 0x00080000;
    private const int WsExToolWindow = 0x00000080;
    private const int WsExTopmost = 0x00000008;
    private const int WsExTransparent = 0x00000020;
    private const int WsExNoActivate = 0x08000000;
    private const uint LwaColorKey = 0x00000001;
    private const uint LwaAlpha = 0x00000002;
    private const int SwHide = 0;
    private const int SwShow = 5;
    private const int SwShowNoActivate = 4;
    private static readonly IntPtr HwndTopmost = new(-1);
    private const uint SwpNoActivate = 0x0010;
    private const uint SwpShowWindow = 0x0040;
    private const int IdcCross = 32515;
    private const int VkEscape = 0x1B;
    private const int WaInactive = 0;
    private const int PsSolid = 0;
    private const int HollowBrush = 4;
    private const int DefaultGuiFont = 17;
    private const int Transparent = 1;
    private const uint DtVCenter = 0x0004;
    private const uint DtSingleLine = 0x0020;
    private const uint DtNoPrefix = 0x0800;

    private const uint WmDestroy = 0x0002;
    private const uint WmActivate = 0x0006;
    private const uint WmClose = 0x0010;
    private const uint WmPaint = 0x000F;
    private const uint WmEraseBkgnd = 0x0014;
    private const uint WmSetCursor = 0x0020;
    private const uint WmKeyDown = 0x0100;
    private const uint WmMouseMove = 0x0200;
    private const uint WmLButtonDown = 0x0201;
    private const uint WmLButtonUp = 0x0202;
    private const uint WmRButtonDown = 0x0204;

    private static readonly WndProcDelegate WndProcCallback = WndProc;
    private static readonly WndProcDelegate BandWndProcCallback = BandWndProc;
    private static readonly object Gate = new();

    private static bool _classRegistered;
    private static PickerState? _state;

    /// <summary>
    /// 範囲を選ばせる。取り消されたら <see langword="null"/> が返る。
    /// </summary>
    /// <param name="targetWindow">範囲の基準になる FF14 のウィンドウ。</param>
    public static Task<RectInt32?> PickAsync(IntPtr targetWindow)
    {
        if (targetWindow == IntPtr.Zero) throw new ArgumentException("A target window is required.", nameof(targetWindow));

        var completion = new TaskCompletionSource<RectInt32?>(TaskCreationOptions.RunContinuationsAsynchronously);
        lock (Gate)
        {
            if (_state is not null)
            {
                completion.SetException(new InvalidOperationException("A region selection is already running."));
                return completion.Task;
            }

            _state = new PickerState { Completion = completion };
        }

        var thread = new Thread(() => Run(targetWindow))
        {
            IsBackground = true,
            Name = "DaitaiMeter region picker",
        };
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        return completion.Task;
    }

    /// <summary>保存済み範囲を FF14 のウィンドウ上に表示する。</summary>
    public static async Task<bool> ShowPreviewAsync(IntPtr targetWindow, RectInt32 region)
    {
        if (targetWindow == IntPtr.Zero || region.Width <= 0 || region.Height <= 0) return false;

        PickerState state;
        lock (Gate)
        {
            if (_state is not null) return false;
            state = new PickerState
            {
                Completion = new TaskCompletionSource<RectInt32?>(TaskCreationOptions.RunContinuationsAsynchronously),
                PreviewOnly = true,
                HasAnchor = true,
                Anchor = new NativePoint { X = region.X, Y = region.Y },
                Current = new NativePoint { X = region.X + region.Width, Y = region.Y + region.Height },
            };
            _state = state;
        }

        var thread = new Thread(() => RunPreview(targetWindow))
        {
            IsBackground = true,
            Name = "DaitaiMeter region preview",
        };
        thread.SetApartmentState(ApartmentState.STA);
        thread.Start();
        try
        {
            return await state.Ready.Task.ConfigureAwait(false);
        }
        catch (Exception)
        {
            return false;
        }
    }

    /// <summary>現在表示している範囲プレビューを閉じる。</summary>
    public static async Task HidePreviewAsync()
    {
        PickerState? state;
        lock (Gate)
        {
            state = _state?.PreviewOnly == true ? _state : null;
        }

        if (state is null) return;
        try
        {
            await state.Ready.Task.ConfigureAwait(false);
        }
        catch (Exception)
        {
            return;
        }

        if (state.BandWindow != IntPtr.Zero)
        {
            PostMessageW(state.BandWindow, WmClose, IntPtr.Zero, IntPtr.Zero);
        }
        await state.Completion.Task.ConfigureAwait(false);
    }

    private static void RunPreview(IntPtr targetWindow)
    {
        var state = _state!;
        try
        {
            if (!GetClientRect(targetWindow, out var client) || client.Right <= client.Left || client.Bottom <= client.Top)
                throw new InvalidOperationException("FF14 のウィンドウを取得できませんでした。");
            var origin = default(NativePoint);
            if (!ClientToScreen(targetWindow, ref origin))
                throw new InvalidOperationException("FF14 のウィンドウ位置を取得できませんでした。");
            if (!EnsureClassRegistered(GetModuleHandleW(null)))
                throw new InvalidOperationException("範囲表示ウィンドウを作成できませんでした。");

            state.Origin = origin;
            UpdateBand(state);
            if (state.BandWindow == IntPtr.Zero)
                throw new InvalidOperationException("範囲表示ウィンドウを作成できませんでした。");
            state.Ready.TrySetResult(true);

            while (GetMessageW(out var message, IntPtr.Zero, 0, 0) > 0)
            {
                DispatchMessageW(ref message);
            }
        }
        catch (Exception exception)
        {
            state.Ready.TrySetException(exception);
            state.Completion.TrySetException(exception);
        }
        finally
        {
            Finish(state, null);
            lock (Gate)
            {
                if (ReferenceEquals(_state, state)) _state = null;
            }
        }
    }

    private static void Run(IntPtr targetWindow)
    {
        var state = _state!;
        try
        {
            if (!GetClientRect(targetWindow, out var client) || client.Right <= client.Left || client.Bottom <= client.Top)
            {
                state.Completion.TrySetException(new InvalidOperationException("FF14 のウィンドウに選択できる領域がありません。"));
                return;
            }

            var origin = default(NativePoint);
            if (!ClientToScreen(targetWindow, ref origin))
            {
                state.Completion.TrySetException(new InvalidOperationException("FF14 のウィンドウの位置を取得できませんでした。"));
                return;
            }

            var instance = GetModuleHandleW(null);
            if (!EnsureClassRegistered(instance))
            {
                state.Completion.TrySetException(new InvalidOperationException("選択用のウィンドウを作成できませんでした。"));
                return;
            }

            var hwnd = CreateWindowExW(
                WsExLayered | WsExToolWindow | WsExTopmost,
                ClassName,
                string.Empty,
                WsPopup | WsVisible,
                origin.X,
                origin.Y,
                client.Right - client.Left,
                client.Bottom - client.Top,
                IntPtr.Zero,
                IntPtr.Zero,
                instance,
                IntPtr.Zero);
            if (hwnd == IntPtr.Zero)
            {
                state.Completion.TrySetException(new InvalidOperationException("選択用のウィンドウを作成できませんでした。"));
                return;
            }

            state.Window = hwnd;
            state.Origin = origin;
            // 入力用の窓はほぼ透明にする。色キーだとクリックも抜けてしまうので使わない。
            SetLayeredWindowAttributes(hwnd, 0, 1, LwaAlpha);
            ShowWindow(hwnd, SwShow);
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);

            while (GetMessageW(out var message, IntPtr.Zero, 0, 0) > 0)
            {
                TranslateMessage(ref message);
                DispatchMessageW(ref message);
            }
        }
        catch (Exception exception)
        {
            state.Completion.TrySetException(exception);
        }
        finally
        {
            state.Completion.TrySetResult(null);
            lock (Gate)
            {
                _state = null;
            }
        }
    }

    private static bool EnsureClassRegistered(IntPtr instance)
    {
        if (_classRegistered) return true;

        var windowClass = new WndClassEx
        {
            cbSize = Marshal.SizeOf<WndClassEx>(),
            lpfnWndProc = WndProcCallback,
            hInstance = instance,
            lpszClassName = ClassName,
            hCursor = LoadCursorW(IntPtr.Zero, (IntPtr)IdcCross),
        };
        if (RegisterClassExW(ref windowClass) == 0) return false;

        var bandClass = new WndClassEx
        {
            cbSize = Marshal.SizeOf<WndClassEx>(),
            lpfnWndProc = BandWndProcCallback,
            hInstance = instance,
            lpszClassName = BandClassName,
        };
        if (RegisterClassExW(ref bandClass) == 0) return false;

        _classRegistered = true;
        return true;
    }

    private static IntPtr WndProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam)
    {
        var state = _state;
        if (state is null) return DefWindowProcW(hwnd, message, wParam, lParam);

        try
        {
            return Handle(state, hwnd, message, wParam, lParam);
        }
        catch (Exception exception)
        {
            // ネイティブのコールバックから例外が抜けるとプロセスごと落ちるので、ここで止める。
            state.Completion.TrySetException(exception);
            Finish(state, null);
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
    }

    private static IntPtr Handle(PickerState state, IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam)
    {
        switch (message)
        {
            case WmSetCursor:
                SetCursor(LoadCursorW(IntPtr.Zero, (IntPtr)IdcCross));
                return (IntPtr)1;

            case WmEraseBkgnd:
                return (IntPtr)1;

            case WmPaint:
                PaintOverlay(state);
                return IntPtr.Zero;

            case WmActivate:
                if ((wParam.ToInt64() & 0xFFFF) == WaInactive)
                {
                    // 別のアプリに移ると Esc が届かなくなるので、その時点で取りやめる。
                    if (state.Activated) Finish(state, null);
                }
                else
                {
                    state.Activated = true;
                }
                return IntPtr.Zero;

            case WmKeyDown:
                if ((int)wParam == VkEscape) Finish(state, null);
                return IntPtr.Zero;

            case WmRButtonDown:
                Finish(state, null);
                return IntPtr.Zero;

            case WmLButtonDown:
                {
                    var point = PointFrom(lParam);
                    if (state.HasAnchor)
                    {
                        // 2 点目のクリック。
                        Finish(state, MakeRect(state.Anchor, point));
                    }
                    else
                    {
                        state.Anchor = point;
                        state.Current = point;
                        state.HasAnchor = true;
                        state.Selecting = true;
                        UpdateBand(state);
                    }
                    return IntPtr.Zero;
                }

            case WmMouseMove:
                if (!state.HasAnchor) return IntPtr.Zero;
                state.Current = PointFrom(lParam);
                UpdateBand(state);
                return IntPtr.Zero;

            case WmLButtonUp:
                {
                    if (!state.Selecting) return IntPtr.Zero;
                    state.Selecting = false;
                    var point = PointFrom(lParam);
                    state.Current = point;
                    var rect = MakeRect(state.Anchor, point);
                    if (rect.Width >= MinSize && rect.Height >= MinSize)
                    {
                        Finish(state, rect);
                    }
                    else
                    {
                        // 動いていないので 1 点目として扱い、2 点目のクリックを待つ。
                        UpdateBand(state);
                    }
                    return IntPtr.Zero;
                }

            case WmDestroy:
                PostQuitMessage(0);
                return IntPtr.Zero;
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    private static void Finish(PickerState state, RectInt32? result)
    {
        if (state.Done) return;
        state.Done = true;
        state.Completion.TrySetResult(result);
        if (state.BandWindow != IntPtr.Zero) DestroyWindow(state.BandWindow);
        if (state.Window != IntPtr.Zero) DestroyWindow(state.Window);
    }

    private static IntPtr BandWndProc(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam)
    {
        var state = _state;
        if (state is null) return DefWindowProcW(hwnd, message, wParam, lParam);

        try
        {
            switch (message)
            {
                case WmEraseBkgnd:
                    return (IntPtr)1;

                case WmPaint:
                    PaintBand(state, hwnd);
                    return IntPtr.Zero;

                case WmClose when state.PreviewOnly:
                    Finish(state, null);
                    PostQuitMessage(0);
                    return IntPtr.Zero;
            }
        }
        catch
        {
            // ネイティブのコールバックから例外が抜けるとプロセスごと落ちるので、ここで止める。
        }

        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    /// <summary>選択枠の窓を今のアンカーと現在位置に合わせて作り直す。</summary>
    private static void UpdateBand(PickerState state)
    {
        var rect = MakeRect(state.Anchor, state.Current);
        if (rect.Width <= 0 || rect.Height <= 0)
        {
            if (state.BandWindow != IntPtr.Zero) ShowWindow(state.BandWindow, SwHide);
            return;
        }

        var x = state.Origin.X + rect.X - BandMargin;
        var y = state.Origin.Y + rect.Y - BandMargin;
        var width = rect.Width + (BandMargin * 2);
        var height = rect.Height + (BandMargin * 2);

        if (state.BandWindow == IntPtr.Zero)
        {
            state.BandWindow = CreateBandWindow(GetModuleHandleW(null), x, y, width, height);
            if (state.BandWindow == IntPtr.Zero) return;

            SetLayeredWindowAttributes(state.BandWindow, ColorKey, SelectionAlpha, LwaColorKey | LwaAlpha);
            ShowWindow(state.BandWindow, SwShowNoActivate);
        }
        else
        {
            SetWindowPos(state.BandWindow, HwndTopmost, x, y, width, height, SwpNoActivate | SwpShowWindow);
        }

        InvalidateRect(state.BandWindow, IntPtr.Zero, false);
    }

    private static void PaintOverlay(PickerState state)
    {
        if (!GetClientRect(state.Window, out var client)) return;

        var hdc = BeginPaint(state.Window, out var paint);
        if (hdc == IntPtr.Zero) return;

        try
        {
            // 入力用の窓はほぼ透明なので、中身は何でもよい。
            var brush = CreateSolidBrush(0x00000000);
            var rect = new NativeRect { Left = 0, Top = 0, Right = client.Right, Bottom = client.Bottom };
            FillRect(hdc, ref rect, brush);
            DeleteObject(brush);
        }
        finally
        {
            EndPaint(state.Window, ref paint);
        }
    }

    private static IntPtr CreateBandWindow(IntPtr instance, int x, int y, int width, int height) =>
        CreateWindowExW(
            WsExLayered | WsExToolWindow | WsExTopmost | WsExTransparent | WsExNoActivate,
            BandClassName,
            string.Empty,
            WsPopup,
            x,
            y,
            width,
            height,
            IntPtr.Zero,
            IntPtr.Zero,
            instance,
            IntPtr.Zero);

    private static void PaintBand(PickerState state, IntPtr hwnd)
    {
        if (!GetClientRect(hwnd, out var client)) return;

        var hdc = BeginPaint(hwnd, out var paint);
        if (hdc == IntPtr.Zero) return;

        try
        {
            var keyBrush = CreateSolidBrush(ColorKey);
            var keyRect = new NativeRect { Left = 0, Top = 0, Right = client.Right, Bottom = client.Bottom };
            FillRect(hdc, ref keyRect, keyBrush);
            DeleteObject(keyBrush);

            var rect = MakeRect(state.Anchor, state.Current);
            if (rect.Width <= 0 || rect.Height <= 0) return;

            var fillRect = new NativeRect
            {
                Left = BandMargin,
                Top = BandMargin,
                Right = BandMargin + rect.Width,
                Bottom = BandMargin + rect.Height,
            };

            var pen = CreatePen(PsSolid, 4, SelectionColor);
            var fillBrush = CreateSolidBrush(SelectionColor);
            var oldPen = SelectObject(hdc, pen);
            var oldBrush = SelectObject(hdc, fillBrush);
            Rectangle(hdc, fillRect.Left, fillRect.Top, fillRect.Right, fillRect.Bottom);
            SelectObject(hdc, oldBrush);
            SelectObject(hdc, oldPen);
            DeleteObject(fillBrush);
            DeleteObject(pen);
        }
        finally
        {
            EndPaint(hwnd, ref paint);
        }
    }

    private static RectInt32 MakeRect(NativePoint a, NativePoint b) => new(
        Math.Min(a.X, b.X),
        Math.Min(a.Y, b.Y),
        Math.Abs(b.X - a.X),
        Math.Abs(b.Y - a.Y));

    private static NativePoint PointFrom(IntPtr lParam)
    {
        var value = lParam.ToInt32();
        return new NativePoint { X = (short)(value & 0xFFFF), Y = (short)((value >> 16) & 0xFFFF) };
    }

    private sealed class PickerState
    {
        public IntPtr Window;
        public IntPtr BandWindow;
        public NativePoint Origin;
        public TaskCompletionSource<RectInt32?> Completion = null!;
        public TaskCompletionSource<bool> Ready { get; } =
            new(TaskCreationOptions.RunContinuationsAsynchronously);
        public bool HasAnchor;
        public bool Selecting;
        public bool Activated;
        public bool PreviewOnly;
        public bool Done;
        public NativePoint Anchor;
        public NativePoint Current;
    }

    private delegate IntPtr WndProcDelegate(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);

    [StructLayout(LayoutKind.Sequential)]
    private struct NativePoint
    {
        public int X;
        public int Y;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct NativeRect
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    private struct WndClassEx
    {
        public int cbSize;
        public uint style;
        public WndProcDelegate lpfnWndProc;
        public int cbClsExtra;
        public int cbWndExtra;
        public IntPtr hInstance;
        public IntPtr hIcon;
        public IntPtr hCursor;
        public IntPtr hbrBackground;
        [MarshalAs(UnmanagedType.LPWStr)] public string? lpszMenuName;
        [MarshalAs(UnmanagedType.LPWStr)] public string lpszClassName;
        public IntPtr hIconSm;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Msg
    {
        public IntPtr hwnd;
        public uint message;
        public IntPtr wParam;
        public IntPtr lParam;
        public uint time;
        public NativePoint pt;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct PaintStruct
    {
        public IntPtr hdc;
        public int fErase;
        public NativeRect rcPaint;
        public int fRestore;
        public int fIncUpdate;
        [MarshalAs(UnmanagedType.ByValArray, SizeConst = 32)] public byte[] rgbReserved;
    }

    [DllImport("user32.dll", SetLastError = true)]
    private static extern ushort RegisterClassExW(ref WndClassEx windowClass);

    [DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CreateWindowExW(
        int exStyle, string className, string windowName, uint style,
        int x, int y, int width, int height,
        IntPtr parent, IntPtr menu, IntPtr instance, IntPtr param);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DestroyWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern IntPtr DefWindowProcW(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetLayeredWindowAttributes(IntPtr hwnd, int colorKey, byte alpha, uint flags);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool ShowWindow(IntPtr hwnd, int command);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetWindowPos(IntPtr hwnd, IntPtr insertAfter, int x, int y, int width, int height, uint flags);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool SetForegroundWindow(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern IntPtr SetFocus(IntPtr hwnd);

    [DllImport("user32.dll")]
    private static extern IntPtr SetCursor(IntPtr cursor);

    [DllImport("user32.dll")]
    private static extern IntPtr LoadCursorW(IntPtr instance, IntPtr name);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool PostMessageW(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool GetClientRect(IntPtr hwnd, out NativeRect rect);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool ClientToScreen(IntPtr hwnd, ref NativePoint point);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool InvalidateRect(IntPtr hwnd, IntPtr rect, [MarshalAs(UnmanagedType.Bool)] bool erase);

    [DllImport("user32.dll")]
    private static extern IntPtr BeginPaint(IntPtr hwnd, out PaintStruct paint);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool EndPaint(IntPtr hwnd, ref PaintStruct paint);

    [DllImport("user32.dll")]
    private static extern int FillRect(IntPtr hdc, ref NativeRect rect, IntPtr brush);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreateSolidBrush(int color);

    [DllImport("gdi32.dll")]
    private static extern IntPtr CreatePen(int style, int width, int color);

    [DllImport("gdi32.dll")]
    private static extern IntPtr SelectObject(IntPtr hdc, IntPtr obj);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool DeleteObject(IntPtr obj);

    [DllImport("gdi32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool Rectangle(IntPtr hdc, int left, int top, int right, int bottom);

    [DllImport("gdi32.dll")]
    private static extern int SetBkMode(IntPtr hdc, int mode);

    [DllImport("gdi32.dll")]
    private static extern int SetTextColor(IntPtr hdc, int color);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int DrawTextW(IntPtr hdc, string text, int length, ref NativeRect rect, uint format);

    [DllImport("user32.dll")]
    private static extern int GetMessageW(out Msg message, IntPtr hwnd, uint min, uint max);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    private static extern bool TranslateMessage(ref Msg message);

    [DllImport("user32.dll")]
    private static extern IntPtr DispatchMessageW(ref Msg message);

    [DllImport("user32.dll")]
    private static extern void PostQuitMessage(int code);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr GetModuleHandleW(string? name);
}
