using System.Windows;
using System.Windows.Controls;

namespace BiliDesktop;

public partial class CookieLoginWindow : Window
{
    internal string SubmittedCookie { get; private set; } = "";

    public CookieLoginWindow()
    {
        InitializeComponent();
        SignInButton.SetResourceReference(ContentControl.ContentProperty, Localizer.Key("登录"));
        DismissButton.SetResourceReference(ContentControl.ContentProperty, Localizer.Key("取消"));
        Closed += (_, _) => CookieInput.Clear();
    }

    private void CookieInput_Changed(object sender, RoutedEventArgs e)
    {
        using var input = CookieInput.SecurePassword;
        if (SignInButton is not null) SignInButton.IsEnabled = input.Length > 0;
    }

    private void SignIn_Click(object sender, RoutedEventArgs e)
    {
        var input = CookieInput.Password;
        if (string.IsNullOrWhiteSpace(input)) return;
        SubmittedCookie = input;
        DialogResult = true;
    }
}
