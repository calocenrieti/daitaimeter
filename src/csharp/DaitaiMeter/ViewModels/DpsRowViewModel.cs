using System.ComponentModel;
using System.Runtime.CompilerServices;
using DaitaiMeter.Core;
using Microsoft.UI;
using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Media;
using Windows.UI;
using Windows.UI.Text;

namespace DaitaiMeter.ViewModels;

/// <summary>DPS 画面の 1 行。並べ替えても同じインスタンスを使い回す。</summary>
internal sealed class DpsRowViewModel : INotifyPropertyChanged
{
    private static SolidColorBrush? averageBrush;
    private static SolidColorBrush? registeredBrush;
    private static SolidColorBrush? memberBrush;

    private DpsRowKind _kind;
    private string _label = string.Empty;
    private double _percent;
    private string _dpsText = string.Empty;
    private string _peakDpsText = string.Empty;
    private string _damageText = string.Empty;
    private Brush _barBrush = new SolidColorBrush(Colors.Gray);
    private Visibility _rowVisibility = Visibility.Collapsed;

    /// <summary>行を作る。</summary>
    /// <param name="key">並べ替えても変わらない識別子。</param>
    public DpsRowViewModel(string key) => Key = key;

    /// <inheritdoc />
    public event PropertyChangedEventHandler? PropertyChanged;

    /// <summary>並べ替えても変わらない識別子。</summary>
    public string Key { get; private set; }

    /// <summary>行の種類。</summary>
    public DpsRowKind Kind
    {
        get => _kind;
        private set => Set(ref _kind, value);
    }

    /// <summary>表示する名前。</summary>
    public string Label
    {
        get => _label;
        private set => Set(ref _label, value);
    }

    /// <summary>名前の太さ。登録者だけ目立たせる。</summary>
    public FontWeight LabelWeight => _kind == DpsRowKind.Registered ? FontWeights.Bold : FontWeights.Normal;

    /// <summary>1 位を 100 とした割合。</summary>
    public double Percent
    {
        get => _percent;
        private set => Set(ref _percent, value);
    }

    /// <summary>DPS の表示文字列。</summary>
    public string DpsText
    {
        get => _dpsText;
        private set => Set(ref _dpsText, value);
    }

    /// <summary>計測開始後の最大 DPS の表示文字列。</summary>
    public string PeakDpsText
    {
        get => _peakDpsText;
        private set => Set(ref _peakDpsText, value);
    }

    /// <summary>累積ダメージの表示文字列。</summary>
    public string DamageText
    {
        get => _damageText;
        private set => Set(ref _damageText, value);
    }

    /// <summary>プログレスバーの色。</summary>
    public Brush BarBrush
    {
        get => _barBrush;
        private set => Set(ref _barBrush, value);
    }

    /// <summary>固定スロットの表示状態。</summary>
    public Visibility RowVisibility
    {
        get => _rowVisibility;
        private set => Set(ref _rowVisibility, value);
    }

    /// <summary>未使用スロットを非表示にして値を空にする。</summary>
    public void ClearSlot()
    {
        Key = string.Empty;
        RowVisibility = Visibility.Collapsed;
        Set(ref _label, string.Empty, nameof(Label));
        ClearValues();
    }

    /// <summary>DPS表示値だけを初期化する。</summary>
    public void ClearValues()
    {
        Set(ref _percent, 0.0, nameof(Percent));
        Set(ref _dpsText, "0", nameof(DpsText));
        Set(ref _peakDpsText, "0", nameof(PeakDpsText));
        Set(ref _damageText, "0", nameof(DamageText));
    }

    /// <summary>行の内容を更新する。</summary>
    /// <param name="row">新しい値。</param>
    /// <param name="showMembers">登録者以外のメンバーを出すか。</param>
    /// <param name="peakDps">計測開始後の最大 DPS。</param>
    public void Update(DpsRow row, bool showMembers, double peakDps)
    {
        var kind = row.Kind;
        var label = row.Label;
        var percent = Math.Clamp(row.Ratio * 100.0, 0.0, 100.0);
        var dpsText = row.Dps.ToString("N0");
        var peakDpsText = peakDps.ToString("N0");
        var damageText = row.Damage.ToString("N0");
        var barBrush = BrushFor(kind);

        if (_kind == kind &&
            _label == label &&
            _percent == percent &&
            _dpsText == dpsText &&
            _peakDpsText == peakDpsText &&
            _damageText == damageText &&
            ReferenceEquals(_barBrush, barBrush))
        {
            return;
        }

        var kindChanged = _kind != kind;
        Key = row.Key;
        RowVisibility = Visibility.Visible;
        Set(ref _kind, kind, nameof(Kind));
        Set(ref _label, label, nameof(Label));
        Set(ref _percent, percent, nameof(Percent));
        Set(ref _dpsText, dpsText, nameof(DpsText));
        Set(ref _peakDpsText, peakDpsText, nameof(PeakDpsText));
        Set(ref _damageText, damageText, nameof(DamageText));
        Set(ref _barBrush, barBrush, nameof(BarBrush));
        if (kindChanged)
        {
            Raise(nameof(LabelWeight));
        }
    }

    private static Brush BrushFor(DpsRowKind kind) => kind switch
    {
        DpsRowKind.Average => averageBrush ??= new SolidColorBrush(Color.FromArgb(255, 0x9A, 0x9A, 0x9A)),
        DpsRowKind.Registered => registeredBrush ??= new SolidColorBrush(Color.FromArgb(255, 0xE8, 0xA3, 0x3D)),
        _ => memberBrush ??= new SolidColorBrush(Color.FromArgb(255, 0x4C, 0x8B, 0xF5)),
    };

    private void Set<T>(ref T field, T value, [CallerMemberName] string? propertyName = null)
    {
        if (EqualityComparer<T>.Default.Equals(field, value))
        {
            return;
        }

        field = value;
        Raise(propertyName);
    }

    private void Raise(string? propertyName) =>
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(propertyName));
}
