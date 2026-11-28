using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;

namespace BiliDesktop;

public partial class UploaderView : UserControl, IDisposable
{
    private readonly BiliApi api;
    private CancellationTokenSource? cancellation;
    private bool closed;

    public UploaderView(BiliApi api)
    {
        this.api = api; InitializeComponent();
        Localizer.TrackStatuses(Status);
    }
    internal BatchView? Batch => BatchHost.Content as BatchView;
    public void Dispose() { closed = true; cancellation?.Cancel(); Batch?.StopQueuing(); }
    internal void SuggestAuthor(long? mid)
    {
        if (mid is > 0 && string.IsNullOrWhiteSpace(Input.Text)) Input.Text = mid.Value.ToString();
    }
    internal Task SelectAuthorAsync(long mid)
    {
        if (Batch?.CanLeave() == false) return Task.CompletedTask;
        Input.Text = mid.ToString();
        return FetchAsync();
    }
    private void Cancel_Click(object sender, RoutedEventArgs e) { cancellation?.Cancel(); Cancel.IsEnabled = false; Status.Text = "正在停止查询…"; }
    private async void Input_KeyDown(object sender, KeyEventArgs e)
    {
        if (e.Key != Key.Enter || cancellation is not null) return;
        e.Handled = true; await FetchAsync();
    }
    private async void Fetch_Click(object sender, RoutedEventArgs e) { if (cancellation is null) await FetchAsync(); }

    private async Task FetchAsync()
    {
        if (closed || Batch?.CanLeave() == false) return;
        if (!BiliApi.TryParseUploader(Input.Text, out var mid)) { Status.Text = "请输入有效的 UID 或 UP 主主页链接。"; return; }
        using var token = new CancellationTokenSource();
        cancellation?.Cancel();
        BatchHost.Content = null;
        cancellation = token; Fetch.IsEnabled = false; Input.IsEnabled = false; Cancel.IsEnabled = true; Status.Text = "正在查询…";
        try
        {
            var items = await api.GetUploaderVideosAsync(mid, new Progress<int>(n => { if (!closed && !token.IsCancellationRequested) Status.Text = $"已读取 {n} 个视频…"; }), token.Token);
            if (closed || token.IsCancellationRequested) return;
            if (items.Count == 0) { Status.Text = "没有可访问的投稿视频。"; return; }
            Status.Text = $"共读取 {items.Count} 个视频";
            BatchHost.Content = new BatchView(api, null, items, null, null);
        }
        catch (OperationCanceledException) { if (!closed && ReferenceEquals(cancellation, token)) Status.Text = "已停止查询。"; }
        catch (Exception ex) { if (!closed && ReferenceEquals(cancellation, token)) Status.Text = "查询失败：" + ex.Message; }
        finally
        {
            if (ReferenceEquals(cancellation, token))
            {
                cancellation = null;
                if (!closed) { Fetch.IsEnabled = true; Input.IsEnabled = true; Cancel.IsEnabled = false; }
            }
        }
    }
}
