using System.Text.Json;
using DaitaiMeter.Core;
using DaitaiMeter.Core.Timeline;
using DaitaiMeter.Services;
using Microsoft.Data.Sqlite;
using Microsoft.UI;
using Microsoft.UI.Text;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Shapes;
using Windows.Foundation;

namespace DaitaiMeter.Views;

/// <summary>保存済みバトルログを時間軸で確認する画面。</summary>
public sealed partial class TimelinePage : Page
{
    private const double LeftLabelWidth = 150;
    private const double TopRulerHeight = 38;
    private const double RowHeight = 70;
    private const double PixelsPerMinute = 900;
    private const double RareActorPercent = 1.0;

    private readonly TextBox SessionNameBox = new() { Width = 240, PlaceholderText = "保存名（省略時は日時）" };
    private readonly Button SaveButton = new() { Content = "SQLiteへ保存", IsEnabled = false };
    private readonly Button DeleteButton = new() { Content = "選択項目を削除", IsEnabled = false };
    private readonly TextBlock StatusText = new() { Opacity = 0.7, TextWrapping = TextWrapping.Wrap };
    private readonly ListView TemporaryList = new();
    private readonly ListView PersistentList = new();
    private readonly TextBlock TimelineTitle = new() { FontSize = 16, FontWeight = FontWeights.SemiBold };
    private readonly Slider ZoomSlider = new()
    {
        Width = 140,
        Minimum = 50,
        Maximum = 1000,
        StepFrequency = 10,
        Value = 100,
    };
    private readonly TextBlock ZoomText = new() { Width = 44, TextAlignment = TextAlignment.Right, Text = "100%" };
    private readonly Canvas TimelineCanvas = new() { Background = new SolidColorBrush(Colors.Transparent) };
    private readonly Canvas TimelineRulerCanvas = new() { Height = TopRulerHeight };
    private readonly Canvas TimelineLabelsCanvas = new() { Width = LeftLabelWidth };
    private readonly ScrollViewer TimelineRulerScroll = new()
    {
        HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden,
        HorizontalScrollMode = ScrollMode.Enabled,
        VerticalScrollBarVisibility = ScrollBarVisibility.Hidden,
        VerticalScrollMode = ScrollMode.Disabled,
        ZoomMode = ZoomMode.Disabled,
        IsHitTestVisible = false,
    };
    private readonly ScrollViewer TimelineLabelsScroll = new()
    {
        HorizontalScrollBarVisibility = ScrollBarVisibility.Hidden,
        HorizontalScrollMode = ScrollMode.Disabled,
        VerticalScrollBarVisibility = ScrollBarVisibility.Hidden,
        VerticalScrollMode = ScrollMode.Enabled,
        ZoomMode = ZoomMode.Disabled,
        IsHitTestVisible = false,
    };
    private readonly ScrollViewer TimelineScroll = new()
    {
        HorizontalScrollBarVisibility = ScrollBarVisibility.Auto,
        HorizontalScrollMode = ScrollMode.Enabled,
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto,
        VerticalScrollMode = ScrollMode.Enabled,
        ZoomMode = ZoomMode.Disabled,
        ManipulationMode = Microsoft.UI.Xaml.Input.ManipulationModes.None,
    };
    private readonly TemporaryTimelineStore _temporaryStore;
    private readonly PersistentTimelineStore _persistentStore = new();
    private IReadOnlyList<TimelineEvent> _currentEvents = Array.Empty<TimelineEvent>();
    private SelectedSession? _selected;
    private Windows.Foundation.Point _dragStart;
    private double _dragHorizontalOffset;
    private double _dragVerticalOffset;
    private UIElement? _dragCaptureTarget;
    private bool _dragging;
    private bool _loading;

    public TimelinePage()
    {
        _temporaryStore = new TemporaryTimelineStore(AppState.Settings.TimelineTemporarySessionCount);
        BuildUi();
        Loaded += OnLoaded;
    }

    private void BuildUi()
    {
        var root = new Grid { Padding = new Thickness(12), RowSpacing = 10 };
        root.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = GridLength.Auto });
        root.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(1, GridUnitType.Star) });

        var refreshButton = new Button();
        refreshButton.Content = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 6,
            Children =
            {
                new SymbolIcon(Symbol.Refresh),
                new TextBlock { Text = "更新", VerticalAlignment = VerticalAlignment.Center },
            },
        };
        refreshButton.Click += OnRefreshClick;
        SaveButton.Click += OnSaveClick;
        DeleteButton.Click += OnDeleteClick;
        var toolbar = new StackPanel
        {
            Orientation = Orientation.Horizontal,
            Spacing = 8,
            Children = { refreshButton, SessionNameBox, SaveButton, DeleteButton },
        };
        root.Children.Add(toolbar);

        StatusText.Text = "一時ログまたは永続ログを選択してください。";
        Grid.SetRow(StatusText, 1);
        root.Children.Add(StatusText);

        var body = new Grid { ColumnSpacing = 12 };
        body.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(260) });
        body.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        Grid.SetRow(body, 2);
        root.Children.Add(body);

        var sessionGrid = new Grid { RowSpacing = 10 };
        sessionGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = GridLength.Auto });
        sessionGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        sessionGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = GridLength.Auto });
        sessionGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(1, GridUnitType.Star) });
        sessionGrid.Children.Add(new TextBlock { Text = "一時データ", FontWeight = FontWeights.SemiBold });
        Grid.SetRow(TemporaryList, 1);
        TemporaryList.SelectionChanged += OnSessionSelectionChanged;
        sessionGrid.Children.Add(TemporaryList);
        var persistentTitle = new TextBlock { Text = "SQLite", FontWeight = FontWeights.SemiBold };
        Grid.SetRow(persistentTitle, 2);
        sessionGrid.Children.Add(persistentTitle);
        Grid.SetRow(PersistentList, 3);
        PersistentList.SelectionChanged += OnSessionSelectionChanged;
        sessionGrid.Children.Add(PersistentList);

        body.Children.Add(new Border
        {
            Padding = new Thickness(10),
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Child = sessionGrid,
        });

        var timelineGrid = new Grid { RowSpacing = 6 };
        timelineGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = GridLength.Auto });
        timelineGrid.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(1, GridUnitType.Star) });

        var zoomOutButton = new Button { Content = "－", MinWidth = 32, MinHeight = 32 };
        var zoomInButton = new Button { Content = "+", MinWidth = 32, MinHeight = 32 };
        zoomOutButton.Click += (_, _) => SetZoomPercent(ZoomSlider.Value - 25);
        zoomInButton.Click += (_, _) => SetZoomPercent(ZoomSlider.Value + 25);
        ZoomSlider.ValueChanged += OnZoomChanged;
        var timelineHeader = new Grid { ColumnSpacing = 8 };
        timelineHeader.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        timelineHeader.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        timelineHeader.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        timelineHeader.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        timelineHeader.ColumnDefinitions.Add(new ColumnDefinition { Width = GridLength.Auto });
        TimelineTitle.Text = "タイムライン";
        timelineHeader.Children.Add(TimelineTitle);
        Grid.SetColumn(zoomOutButton, 1);
        Grid.SetColumn(ZoomSlider, 2);
        Grid.SetColumn(zoomInButton, 3);
        Grid.SetColumn(ZoomText, 4);
        timelineHeader.Children.Add(zoomOutButton);
        timelineHeader.Children.Add(ZoomSlider);
        timelineHeader.Children.Add(zoomInButton);
        timelineHeader.Children.Add(ZoomText);
        timelineGrid.Children.Add(timelineHeader);

        TimelineRulerScroll.Content = TimelineRulerCanvas;
        TimelineLabelsScroll.Content = TimelineLabelsCanvas;
        TimelineScroll.Content = TimelineCanvas;
        TimelineScroll.ViewChanged += (_, _) => SyncPinnedHeaders();
        TimelineScroll.PointerPressed += OnTimelinePointerPressed;
        TimelineScroll.PointerMoved += OnTimelinePointerMoved;
        TimelineScroll.PointerReleased += OnTimelinePointerReleased;
        TimelineScroll.PointerCanceled += OnTimelinePointerReleased;
        TimelineScroll.PointerCaptureLost += OnTimelinePointerReleased;
        TimelineCanvas.PointerPressed += OnTimelinePointerPressed;
        TimelineCanvas.PointerMoved += OnTimelinePointerMoved;
        TimelineCanvas.PointerReleased += OnTimelinePointerReleased;
        TimelineCanvas.PointerCanceled += OnTimelinePointerReleased;
        TimelineCanvas.PointerCaptureLost += OnTimelinePointerReleased;

        var timelineViewport = new Grid();
        timelineViewport.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(LeftLabelWidth) });
        timelineViewport.ColumnDefinitions.Add(new ColumnDefinition { Width = new GridLength(1, GridUnitType.Star) });
        timelineViewport.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(TopRulerHeight) });
        timelineViewport.RowDefinitions.Add(new Microsoft.UI.Xaml.Controls.RowDefinition { Height = new GridLength(1, GridUnitType.Star) });

        var corner = new Border
        {
            BorderThickness = new Thickness(0, 0, 1, 1),
            Child = new TextBlock
            {
                Text = "レーン",
                VerticalAlignment = VerticalAlignment.Center,
                HorizontalAlignment = HorizontalAlignment.Center,
                FontWeight = FontWeights.SemiBold,
            },
        };
        timelineViewport.Children.Add(corner);
        Grid.SetColumn(TimelineRulerScroll, 1);
        timelineViewport.Children.Add(TimelineRulerScroll);
        Grid.SetRow(TimelineLabelsScroll, 1);
        timelineViewport.Children.Add(TimelineLabelsScroll);
        Grid.SetRow(TimelineScroll, 1);
        Grid.SetColumn(TimelineScroll, 1);
        timelineViewport.Children.Add(TimelineScroll);

        Grid.SetRow(timelineViewport, 1);
        timelineGrid.Children.Add(timelineViewport);
        var timelineBorder = new Border
        {
            Padding = new Thickness(8),
            CornerRadius = new CornerRadius(8),
            BorderThickness = new Thickness(1),
            Child = timelineGrid,
        };
        Grid.SetColumn(timelineBorder, 1);
        body.Children.Add(timelineBorder);
        Content = root;
    }

    private async void OnLoaded(object sender, RoutedEventArgs e) => await RefreshAsync();

    private async void OnRefreshClick(object sender, RoutedEventArgs e) => await RefreshAsync();

    private void OnZoomChanged(
        object sender,
        Microsoft.UI.Xaml.Controls.Primitives.RangeBaseValueChangedEventArgs e) =>
        ApplyZoom(e.NewValue);

    private void SetZoomPercent(double percent)
    {
        var clamped = Math.Clamp(percent, ZoomSlider.Minimum, ZoomSlider.Maximum);
        if (Math.Abs(clamped - ZoomSlider.Value) < 0.01)
        {
            ApplyZoom(clamped);
            return;
        }

        ZoomSlider.Value = clamped;
    }

    private void ApplyZoom(double percent)
    {
        ZoomText.Text = $"{Math.Round(percent):0}%";
        RenderTimeline(_currentEvents);
        SyncPinnedHeaders();
    }

    private async Task RefreshAsync()
    {
        if (_loading) return;
        _loading = true;
        try
        {
            StatusText.Text = "ログを読み込んでいます…";
            await _temporaryStore.PruneAsync();
            var temporary = await _temporaryStore.ListAsync();
            var persistent = await _persistentStore.ListAsync();

            _selected = null;
            SaveButton.IsEnabled = false;
            DeleteButton.IsEnabled = false;
            TemporaryList.SelectedItem = null;
            PersistentList.SelectedItem = null;
            TimelineTitle.Text = "タイムライン";
            RenderTimeline(Array.Empty<TimelineEvent>());

            TemporaryList.ItemsSource = temporary
                .Select(session => new ListViewItem
                {
                    Content = FormatTemporary(session),
                    Tag = new SelectedSession(session.Metadata.SessionId, true, session.FilePath),
                })
                .ToList();
            PersistentList.ItemsSource = persistent
                .Select(session => new ListViewItem
                {
                    Content = session.DisplayName ?? session.CreatedAtUtc.ToLocalTime().ToString("yyyy/MM/dd HH:mm"),
                    Tag = new SelectedSession(session.SessionId, false),
                })
                .ToList();

            StatusText.Text = temporary.Count == 0 && persistent.Count == 0
                ? "ログはまだありません。バトルログを取得すると、ここにタイムラインが表示されます。"
                : $"一時 {temporary.Count} 件 ／ SQLite {persistent.Count} 件";
        }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException or JsonException or NotSupportedException or SqliteException)
        {
            StatusText.Text = "タイムラインログを読み込めませんでした: " + exception.Message;
        }
        finally
        {
            _loading = false;
        }
    }

    private async void OnSessionSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_loading || e.AddedItems.Count == 0) return;
        var selected = (e.AddedItems[0] as ListViewItem)?.Tag as SelectedSession;
        if (selected is null) return;

        if (!ReferenceEquals(sender, TemporaryList)) TemporaryList.SelectedItem = null;
        if (!ReferenceEquals(sender, PersistentList)) PersistentList.SelectedItem = null;
        _selected = selected;
        SaveButton.IsEnabled = selected.IsTemporary;
        DeleteButton.IsEnabled = true;
        SessionNameBox.Text = string.Empty;
        await RenderSelectedAsync();
    }

    private async Task RenderSelectedAsync()
    {
        if (_selected is null) return;
        try
        {
            IReadOnlyList<TimelineEvent> events;
            string title;
            if (_selected.IsTemporary)
            {
                var temporary = await _temporaryStore.ReadAsync(_selected.FilePath!);
                events = temporary.Events;
                title = FormatTemporary(temporary);
            }
            else
            {
                var persistent = await _persistentStore.GetAsync(_selected.SessionId);
                if (persistent is null)
                {
                    StatusText.Text = "選択したセッションは見つかりません。";
                    return;
                }
                events = persistent.Events;
                title = persistent.Session.DisplayName ??
                    persistent.Session.CreatedAtUtc.ToLocalTime().ToString("yyyy/MM/dd HH:mm");
            }

            TimelineTitle.Text = title;
            RenderTimeline(events);
            StatusText.Text = $"イベント {events.Count:N0} 件";
        }
        catch (Exception exception) when (exception is IOException or JsonException or InvalidDataException or NotSupportedException or SqliteException)
        {
            StatusText.Text = "選択したセッションを表示できませんでした: " + exception.Message;
        }
    }

    private async void OnSaveClick(object sender, RoutedEventArgs e)
    {
        if (_selected is not { IsTemporary: true } selected) return;
        SaveButton.IsEnabled = false;
        try
        {
            var fallback = DateTimeOffset.Now.ToString("yyyy/MM/dd HH:mm");
            var name = string.IsNullOrWhiteSpace(SessionNameBox.Text) ? fallback : SessionNameBox.Text;
            await _persistentStore.ImportAsync(selected.FilePath!, name, deleteTemporaryFile: false);
            StatusText.Text = "SQLiteへ保存しました。一時データは残しています。";
            await RefreshAsync();
        }
        catch (Exception exception) when (exception is IOException or JsonException or InvalidOperationException or SqliteException)
        {
            StatusText.Text = "SQLiteへ保存できませんでした: " + exception.Message;
            SaveButton.IsEnabled = true;
        }
    }

    private async void OnDeleteClick(object sender, RoutedEventArgs e)
    {
        if (_selected is not { } selected) return;
        try
        {
            if (selected.IsTemporary)
            {
                File.Delete(selected.FilePath!);
            }
            else
            {
                await _persistentStore.DeleteAsync(selected.SessionId);
            }
            _selected = null;
            DeleteButton.IsEnabled = false;
            SaveButton.IsEnabled = false;
            RenderTimeline(Array.Empty<TimelineEvent>());
            TimelineTitle.Text = "タイムライン";
            StatusText.Text = selected.IsTemporary ? "一時データを削除しました。" : "SQLiteから削除しました。";
            await RefreshAsync();
        }
        catch (Exception exception) when (exception is IOException or UnauthorizedAccessException or SqliteException)
        {
            StatusText.Text = "データを削除できませんでした: " + exception.Message;
        }
    }

    private void RenderTimeline(IReadOnlyList<TimelineEvent> events)
    {
        _currentEvents = events;
        TimelineCanvas.Children.Clear();
        TimelineRulerCanvas.Children.Clear();
        TimelineLabelsCanvas.Children.Clear();

        var visibleEvents = events.Where(ShouldDisplayEvent).ToList();
        var actorKeyMap = BuildActorKeyMap(visibleEvents);
        var rows = BuildRows(visibleEvents, actorKeyMap);
        var duration = events.Count == 0
            ? TimeSpan.FromMinutes(1)
            : TimeSpan.FromTicks(Math.Max(events.Max(item => item.Timestamp.Ticks), TimeSpan.FromMinutes(1).Ticks));
        var durationMinutes = Math.Max(1, Math.Ceiling(duration.TotalMinutes));
        var horizontalScale = ZoomSlider.Value / 100.0;
        var width = (durationMinutes * PixelsPerMinute * horizontalScale) + 20;
        var height = Math.Max(rows.Count, 1) * RowHeight;

        TimelineCanvas.Width = width;
        TimelineCanvas.Height = height;
        TimelineRulerCanvas.Width = width;
        TimelineLabelsCanvas.Height = height;

        for (var minute = 0; minute <= durationMinutes; minute++)
        {
            var x = minute * PixelsPerMinute * horizontalScale;
            AddShape(TimelineCanvas, new Line
            {
                X1 = x,
                X2 = x,
                Y1 = 0,
                Y2 = height,
                Stroke = new SolidColorBrush(Colors.Gray),
                Opacity = 0.35,
                StrokeThickness = 1,
            });
            AddLabel(TimelineRulerCanvas, $"{minute}:00", x + 4, 8, 12, false, 80);
        }

        for (var index = 0; index < rows.Count; index++)
        {
            var row = rows[index];
            var y = index * RowHeight;
            AddShape(TimelineCanvas, new Line
            {
                X1 = 0,
                X2 = width,
                Y1 = y + RowHeight,
                Y2 = y + RowHeight,
                Stroke = new SolidColorBrush(Colors.Gray),
                Opacity = 0.25,
                StrokeThickness = 1,
            });
            AddLabel(TimelineLabelsCanvas, row.Label, 4, y + 18, 14, true, LeftLabelWidth - 12);
        }

        foreach (var timelineEvent in visibleEvents)
        {
            var rowKey = EventRowKey(timelineEvent, actorKeyMap);
            var rowIndex = rows.FindIndex(row => row.Key == rowKey);
            if (rowIndex < 0) continue;
            var x = TimeToX(timelineEvent.Timestamp, horizontalScale);
            var y = (rowIndex * RowHeight) + 28;

            AddMarker(x, y, timelineEvent, 12, BuildTooltip(timelineEvent));
            if (!string.IsNullOrWhiteSpace(timelineEvent.Action))
            {
                AddLabel(TimelineCanvas, timelineEvent.Action, x + 8, y - 8, 11, false, 180);
            }
        }

        SyncPinnedHeaders();
    }

    private static List<TimelineRow> BuildRows(
        IReadOnlyList<TimelineEvent> events,
        IReadOnlyDictionary<string, string> actorKeyMap)
    {
        var actors = events
            .Select(item => DisplayActor(item, actorKeyMap))
            .DistinctBy(item => item.Key)
            .OrderBy(item => item.Key == "ally" ? 1 : item.Key.StartsWith("unknown", StringComparison.Ordinal) ? 2 : 0)
            .ThenBy(item => item.Label, StringComparer.Ordinal)
            .ToList();
        if (actors.Count == 0)
        {
            actors.Add(new TimelineRow("ally", "味方"));
        }

        var result = new List<TimelineRow>(actors.Count * 3);
        foreach (var actor in actors)
        {
            if (actor.Key != "ally")
            {
                result.Add(new TimelineRow(actor.Key + ":action", actor.Label + "・攻撃"));
            }
            result.Add(new TimelineRow(actor.Key + ":buff", actor.Label + "・バフ"));
            if (actor.Key != "ally")
            {
                result.Add(new TimelineRow(actor.Key + ":debuff", actor.Label + "・デバフ"));
            }
        }
        return result;
    }

    private static bool ShouldDisplayEvent(TimelineEvent item)
    {
        if (item.Kind == TimelineEventKind.BuffGain)
        {
            return item.Lane != TimelineLane.Ally || item.EffectCategory != TimelineEffectCategory.Debuff;
        }

        if (item.Lane == TimelineLane.Ally || string.IsNullOrWhiteSpace(item.Action) ||
            string.Equals(item.Action, "攻撃", StringComparison.Ordinal))
        {
            return false;
        }

        if (item.Kind is TimelineEventKind.Preparation or TimelineEventKind.Cast)
        {
            return true;
        }

        return item.Kind == TimelineEventKind.Damage && item.Pairing is null;
    }

    private static Dictionary<string, string> BuildActorKeyMap(IReadOnlyList<TimelineEvent> events)
    {
        var counts = events
            .GroupBy(ActorKey)
            .ToDictionary(group => group.Key, group => group.Count(), StringComparer.Ordinal);
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var pair in counts)
        {
            var mergeToUnknown = pair.Key.StartsWith("unknown", StringComparison.Ordinal) ||
                (pair.Key != "ally" &&
                 pair.Value * 100.0 <= events.Count * RareActorPercent);
            result[pair.Key] = mergeToUnknown ? "unknown" : pair.Key;
        }
        return result;
    }

    private static TimelineRow DisplayActor(
        TimelineEvent item,
        IReadOnlyDictionary<string, string> actorKeyMap)
    {
        var actorKey = ActorKey(item);
        var displayKey = actorKeyMap.TryGetValue(actorKey, out var mapped) ? mapped : actorKey;
        return new TimelineRow(
            displayKey,
            displayKey == "unknown" ? "不明" : ActorLabel(item));
    }

    private static string EventRowKey(
        TimelineEvent item,
        IReadOnlyDictionary<string, string> actorKeyMap)
    {
        var actorKey = ActorKey(item);
        var displayKey = actorKeyMap.TryGetValue(actorKey, out var mapped) ? mapped : actorKey;
        if (item.Kind != TimelineEventKind.BuffGain)
        {
            return displayKey + ":action";
        }

        return displayKey + (item.EffectCategory == TimelineEffectCategory.Debuff
            ? ":debuff"
            : ":buff");
    }

    private static string ActorKey(TimelineEvent item) => item.Lane switch
    {
        TimelineLane.Ally => "ally",
        TimelineLane.Enemy => "enemy:" + EnemyActor(item),
        _ => "unknown:" + (item.Source ?? item.Target ?? "不明"),
    };

    private static string ActorLabel(TimelineEvent item) => item.Lane switch
    {
        TimelineLane.Ally => "味方",
        TimelineLane.Enemy => EnemyActor(item),
        _ => "不明",
    };

    private static string EnemyActor(TimelineEvent item) =>
        item.Kind is TimelineEventKind.BuffGain or TimelineEventKind.BuffFade
            ? item.Target ?? "不明な敵"
            : item.Source ?? item.Target ?? "不明な敵";

    private void AddMarker(
        double x,
        double y,
        TimelineEvent timelineEvent,
        double size,
        string tooltip)
    {
        Shape marker = timelineEvent.Kind is TimelineEventKind.BuffGain or TimelineEventKind.BuffFade
            ? new Rectangle
            {
                Width = size,
                Height = size,
                RadiusX = 2,
                RadiusY = 2,
                Fill = ColorFor(timelineEvent.Kind),
            }
            : new Ellipse
            {
                Width = size,
                Height = size,
                Fill = ColorFor(timelineEvent.Kind),
            };
        ToolTipService.SetToolTip(marker, tooltip);
        Canvas.SetLeft(marker, x - (size / 2));
        Canvas.SetTop(marker, y);
        TimelineCanvas.Children.Add(marker);
    }

    private static void AddShape(Canvas target, Shape shape) => target.Children.Add(shape);

    private static void AddLabel(
        Canvas target,
        string text,
        double x,
        double y,
        double fontSize,
        bool bold,
        double width)
    {
        var label = new TextBlock
        {
            Text = text,
            FontSize = fontSize,
            FontWeight = bold ? FontWeights.SemiBold : FontWeights.Normal,
            TextTrimming = TextTrimming.CharacterEllipsis,
            Width = width,
            IsHitTestVisible = false,
        };
        Canvas.SetLeft(label, x);
        Canvas.SetTop(label, y);
        target.Children.Add(label);
    }

    private void OnTimelinePointerPressed(object sender, Microsoft.UI.Xaml.Input.PointerRoutedEventArgs e)
    {
        if (e.Handled || !e.GetCurrentPoint(TimelineScroll).Properties.IsLeftButtonPressed)
        {
            return;
        }

        _dragStart = e.GetCurrentPoint(TimelineScroll).Position;
        _dragHorizontalOffset = TimelineScroll.HorizontalOffset;
        _dragVerticalOffset = TimelineScroll.VerticalOffset;
        _dragCaptureTarget = sender as UIElement;
        _dragging = _dragCaptureTarget?.CapturePointer(e.Pointer) == true;
        if (!_dragging)
        {
            return;
        }

        e.Handled = true;
    }

    private void OnTimelinePointerMoved(object sender, Microsoft.UI.Xaml.Input.PointerRoutedEventArgs e)
    {
        if (!_dragging)
        {
            return;
        }

        var current = e.GetCurrentPoint(TimelineScroll).Position;
        TimelineScroll.ChangeView(
            Math.Max(0, _dragHorizontalOffset - (current.X - _dragStart.X)),
            Math.Max(0, _dragVerticalOffset - (current.Y - _dragStart.Y)),
            null,
            true);
        e.Handled = true;
    }

    private void OnTimelinePointerReleased(object sender, Microsoft.UI.Xaml.Input.PointerRoutedEventArgs e)
    {
        if (!_dragging)
        {
            return;
        }

        _dragging = false;
        _dragCaptureTarget?.ReleasePointerCapture(e.Pointer);
        _dragCaptureTarget = null;
        e.Handled = true;
    }

    private void SyncPinnedHeaders()
    {
        TimelineRulerScroll.ChangeView(TimelineScroll.HorizontalOffset, null, null, true);
        TimelineLabelsScroll.ChangeView(null, TimelineScroll.VerticalOffset, null, true);
    }

    private static double TimeToX(TimeSpan timestamp, double horizontalScale) =>
        timestamp.TotalMinutes * PixelsPerMinute * horizontalScale;

    private static SolidColorBrush ColorFor(TimelineEventKind kind) => new(kind switch
    {
        TimelineEventKind.Damage => Colors.OrangeRed,
        TimelineEventKind.Heal => Colors.MediumSeaGreen,
        TimelineEventKind.BuffGain => Colors.DeepSkyBlue,
        TimelineEventKind.BuffFade => Colors.Gray,
        TimelineEventKind.Preparation => Colors.Gold,
        TimelineEventKind.Cast => Colors.MediumPurple,
        TimelineEventKind.CastInterrupted => Colors.Crimson,
        TimelineEventKind.Enmity => Colors.Tomato,
        _ => Colors.LightGray,
    });

    private static string BuildTooltip(TimelineEvent item) =>
        $"{item.Timestamp:hh\\:mm\\:ss} {KindLabel(item.Kind)}\n{item.Action ?? ""}" +
        (item.Value.HasValue ? $"\n{item.Value:N0}" : string.Empty);

    private static string KindLabel(TimelineEventKind kind) => kind switch
    {
        TimelineEventKind.Damage => "攻撃",
        TimelineEventKind.Heal => "回復",
        TimelineEventKind.BuffGain => "効果付与",
        TimelineEventKind.BuffFade => "効果切れ",
        TimelineEventKind.Preparation => "構え",
        TimelineEventKind.Cast => "詠唱",
        TimelineEventKind.CastInterrupted => "詠唱中断",
        TimelineEventKind.Enmity => "敵視",
        _ => "不明",
    };

    private static string FormatTemporary(TemporaryTimelineSession session) =>
        $"{session.Metadata.CreatedAtUtc.ToLocalTime():yyyy/MM/dd HH:mm:ss} ({session.Events.Count:N0})";

    private sealed record SelectedSession(Guid SessionId, bool IsTemporary, string? FilePath = null);
    private sealed record TimelineRow(string Key, string Label);
}
