using System.Windows;
using System.Windows.Controls;

namespace BiliDesktop;

public partial class MainWindow
{
    private readonly string? credentialFile;
    private readonly CancellationTokenSource accountCancellation = new();
    private SavedBiliAccounts savedAccounts = new(null, []);
    private SavedBiliAccount? currentAccount;
    private QrWindow? qrWindow;
    private bool restoringAccountsStarted;
    private bool accountBusy;
    private bool accountStoreReadable = true;
    private bool accountStoreDirty;

    private void InitializeAccountControls()
    {
        Localizer.TrackStatuses(AccountNotice);
        AddAccountLabel.SetResourceReference(TextBlock.TextProperty, Localizer.Key("添加账户"));
        AddAccountButton.SetResourceReference(ToolTipProperty, Localizer.Key("在此 Windows 账户中加密保存登录信息"));
        SavedAccountsLabel.SetResourceReference(TextBlock.TextProperty, Localizer.Key("本机账户"));
        SwitchAccountButton.SetResourceReference(ContentControl.ContentProperty, Localizer.Key("使用此账户"));
        RemoveAccountButton.SetResourceReference(ContentControl.ContentProperty, Localizer.Key("移除本机账户"));
        LogoutButton.SetResourceReference(ToolTipProperty, Localizer.Key("退出当前会话，保留本机账户。"));
        SavedAccountsBox.SelectionChanged += (_, _) => UpdateAccountButtons();
        UpdateAccountButtons();
    }

    private void UpdateAccountButtons()
    {
        var ready = !accountBusy && qrWindow is null && !mainClosed;
        var signedIn = currentAccount is not null;
        var selected = SavedAccountsBox.SelectedItem as SavedBiliAccount;
        VerifyLoginButton.IsEnabled = LogoutButton.IsEnabled = ready && signedIn;
        AddAccountButton.IsEnabled = ready;
        SavedAccountsBox.IsEnabled = ready && savedAccounts.Accounts.Count > 0;
        SwitchAccountButton.IsEnabled = ready && selected is not null && selected.Mid != currentAccount?.Mid;
        RemoveAccountButton.IsEnabled = ready && selected is not null;
    }

    private void UpdateAccountList(long? selectedMid)
    {
        SavedAccountsBox.ItemsSource = savedAccounts.Accounts;
        SavedAccountsBox.SelectedItem = savedAccounts.Accounts.FirstOrDefault(account => account.Mid == selectedMid)
            ?? savedAccounts.Accounts.FirstOrDefault();
        UpdateAccountButtons();
    }

    private async Task RestoreAccountsAsync()
    {
        if (restoringAccountsStarted) return;
        restoringAccountsStarted = true;
        StoredCredential? legacy;
        try { (savedAccounts, legacy) = CredentialStore.LoadAccounts(credentialFile); }
        catch (Exception)
        {
            accountStoreReadable = false;
            AccountNotice.Text = "无法读取保存的登录信息，请重新登录。";
            return;
        }

        UpdateAccountList(savedAccounts.ActiveMid);
        var active = savedAccounts.Accounts.FirstOrDefault(account => account.Mid == savedAccounts.ActiveMid);
        var credential = active?.Credential ?? legacy;
        if (credential is not null)
            await UseCredentialAsync(credential, expectedMid: active?.Mid, restoring: true);
    }

    private async Task RunAccountActionAsync(Func<CancellationToken, Task> action)
    {
        if (mainClosed || accountBusy) return;
        accountBusy = true;
        UpdateAccountButtons();
        AccountNotice.Text = "正在验证…";
        var cancellation = accountCancellation.Token;
        try { await action(cancellation); }
        catch (OperationCanceledException) when (cancellation.IsCancellationRequested) { }
        catch (Exception ex) { if (!mainClosed) AccountNotice.Text = "验证失败：" + ex.Message; }
        finally
        {
            accountBusy = false;
            if (!mainClosed) UpdateAccountButtons();
        }
    }

    private Task UseCredentialAsync(StoredCredential candidate, long? expectedMid = null, bool restoring = false, bool adding = false) =>
        RunAccountActionAsync(async cancellation =>
        {
            var account = await api.GetAccountInfoAsync(candidate.Cookie, cancellation);
            cancellation.ThrowIfCancellationRequested();
            if (expectedMid.HasValue && expectedMid != account.Mid)
                throw new InvalidOperationException("登录信息与所选账户不匹配，请重新登录。");

            var verified = new SavedBiliAccount(account.Mid, account.Name, candidate);
            var activate = !adding || currentAccount is null || currentAccount.Mid == verified.Mid;
            var accountChanged = currentAccount?.Mid != verified.Mid;
            if (activate) ApplyAccount(verified);
            AccountNotice.Text = adding ? "账户已保存。" : "";
            RememberAccount(verified, activate ? verified.Mid : savedAccounts.ActiveMid);
            if (activate && accountChanged && !restoring) ScheduleAccountBackups(verified.Mid);
        });

    private void ApplyAccount(SavedBiliAccount? account)
    {
        var changed = currentAccount?.Mid != account?.Mid || currentAccount?.Credential.Cookie != account?.Credential.Cookie;
        currentAccount = account;
        ShowAccountStatus();
        if (!changed) return;
        api.SetCookie(account?.Credential.Cookie ?? "");
        liveManager?.UpdateCookie(account is null ? "" : api.RecorderCookie);
        if (favoritesView is not null) _ = favoritesView.RefreshAccountAsync();
        _ = ReparseCurrentVideoAsync();
    }

    private void ShowAccountStatus()
    {
        LoginStatus.Text = currentAccount switch
        {
            { Credential.Expires: {} expires } account => $"{account.Name} · 已登录 · Cookie 到期时间 {expires.LocalDateTime:yyyy-MM-dd HH:mm}",
            {} account => $"{account.Name} · 已登录 · 有效期未知",
            _ => "未登录 · 有效期未知"
        };
    }

    private void RememberAccount(SavedBiliAccount account, long? activeMid)
    {
        var previous = savedAccounts.Accounts.FirstOrDefault(saved => saved.Mid == account.Mid);
        var entries = previous == account ? savedAccounts.Accounts : previous is null
            ? [.. savedAccounts.Accounts, account]
            : savedAccounts.Accounts.Select(saved => saved.Mid == account.Mid ? account : saved).ToArray();
        SaveAccountList(new(activeMid, entries), account.Mid);
    }

    private void SaveAccountList(SavedBiliAccounts updated, long? selectedMid)
    {
        if (savedAccounts != updated || accountStoreDirty)
        {
            savedAccounts = updated;
            try
            {
                if (!accountStoreReadable) throw new InvalidOperationException();
                CredentialStore.SaveAccounts(updated, credentialFile);
                accountStoreDirty = false;
            }
            catch (Exception) { accountStoreDirty = true; AccountNotice.Text = "无法保存本机账户。"; }
        }
        UpdateAccountList(selectedMid);
    }

    private void ScheduleAccountBackups(long mid)
    {
        try
        {
            if (backupStore is not null)
                foreach (var rule in backupStore.List().Where(rule => rule.Enabled && rule.AccountId == mid)) backupStore.RunNow(rule.Id);
            RunBackups();
        }
        catch (Exception ex) { Status.Text = "无法安排自动备份：" + ex.Message; }
    }

    private async void VerifyLogin_Click(object sender, RoutedEventArgs e) => await VerifyCurrentAccountAsync();

    private Task VerifyCurrentAccountAsync()
    {
        if (currentAccount is not { } active || qrWindow is not null) return Task.CompletedTask;
        return RunAccountActionAsync(async cancellation =>
        {
            AccountInfo verified;
            try { verified = await api.GetAccountInfoAsync(active.Credential.Cookie, cancellation); }
            catch (BiliSessionExpiredException) when (!cancellation.IsCancellationRequested)
            {
                ApplyAccount(null);
                AccountNotice.Text = "未登录或 Cookie 已失效";
                SaveAccountList(savedAccounts with { ActiveMid = null }, active.Mid);
                return;
            }
            cancellation.ThrowIfCancellationRequested();
            if (verified.Mid != active.Mid) throw new InvalidOperationException("登录信息与所选账户不匹配，请重新登录。");
            currentAccount = active with { Name = verified.Name };
            ShowAccountStatus();
            AccountNotice.Text = "当前登录有效。";
            if (savedAccounts.ActiveMid == active.Mid) RememberAccount(currentAccount, active.Mid);
        });
    }

    private void AddAccount_Click(object sender, RoutedEventArgs e)
    {
        if (!AddAccountButton.IsEnabled) return;
        var menu = AddAccountButton.ContextMenu;
        menu.PlacementTarget = AddAccountButton;
        menu.IsOpen = true;
    }

    private async void CookieLogin_Click(object sender, RoutedEventArgs e)
    {
        if (!AddAccountButton.IsEnabled) return;
        AddAccountButton.ContextMenu.IsOpen = false;
        var dialog = new CookieLoginWindow { Owner = this };
        if (dialog.ShowDialog() != true) return;
        var cookie = dialog.SubmittedCookie.Trim();
        if (cookie.StartsWith("Cookie:", StringComparison.OrdinalIgnoreCase)) cookie = cookie[7..].Trim();
        if (cookie.Length == 0) { AccountNotice.Text = "请输入 Cookie。"; return; }
        await UseCredentialAsync(new(cookie, null), adding: true);
    }

    private void Qr_Click(object sender, RoutedEventArgs e)
    {
        if (!AddAccountButton.IsEnabled) return;
        AddAccountButton.ContextMenu.IsOpen = false;
        var window = new QrWindow(api);
        qrWindow = window;
        AccountNotice.Text = "";
        UpdateAccountButtons();
        window.LoginCompleted += async (cookie, expires) => await UseCredentialAsync(new(cookie, expires), adding: true);
        window.Closed += (_, _) => { qrWindow = null; UpdateAccountButtons(); };
        try { window.Show(); }
        catch { qrWindow = null; UpdateAccountButtons(); throw; }
    }

    private async void SwitchAccount_Click(object sender, RoutedEventArgs e)
    {
        if (SwitchAccountButton.IsEnabled && SavedAccountsBox.SelectedItem is SavedBiliAccount selected)
            await UseCredentialAsync(selected.Credential, expectedMid: selected.Mid);
    }

    private void Logout_Click(object sender, RoutedEventArgs e)
    {
        if (!LogoutButton.IsEnabled) return;
        var mid = currentAccount?.Mid;
        ApplyAccount(null);
        AccountNotice.Text = "";
        SaveAccountList(savedAccounts with { ActiveMid = null }, mid);
    }

    private void RemoveAccount_Click(object sender, RoutedEventArgs e)
    {
        if (!RemoveAccountButton.IsEnabled || SavedAccountsBox.SelectedItem is not SavedBiliAccount selected) return;
        if (currentAccount?.Mid == selected.Mid) ApplyAccount(null);
        AccountNotice.Text = "";
        SaveAccountList(new(savedAccounts.ActiveMid == selected.Mid ? null : savedAccounts.ActiveMid,
            savedAccounts.Accounts.Where(account => account.Mid != selected.Mid).ToArray()), currentAccount?.Mid);
    }
}
