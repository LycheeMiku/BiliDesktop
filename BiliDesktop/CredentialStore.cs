using System.IO;
using System.Security.Cryptography;
using System.Text;
using System.Runtime.Versioning;
using System.Text.Json;

namespace BiliDesktop;

public record StoredCredential(string Cookie, DateTimeOffset? Expires);
internal sealed record SavedBiliAccount(long Mid, string Name, StoredCredential Credential)
{
    [System.Text.Json.Serialization.JsonIgnore]
    public string Label => $"{Name} · UID {Mid}";
    public override string ToString() => Label;
}
internal sealed record SavedBiliAccounts(long? ActiveMid, IReadOnlyList<SavedBiliAccount> Accounts);

[SupportedOSPlatform("windows")]
public static class CredentialStore
{
    private static readonly string PathName = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "BiliDesktop", "account.dat");

    private const string SingleAccountPrefix = "BiliDesktopCredentialV1\n";
    private const string MultipleAccountsPrefix = "BiliDesktopCredentialV2\n";
    public static void Save(string cookie, string? file = null, DateTimeOffset? expires = null) =>
        WriteEncrypted(SingleAccountPrefix + JsonSerializer.Serialize(new StoredCredential(cookie, expires)), file);

    internal static void SaveAccounts(SavedBiliAccounts accounts, string? file = null)
    {
        ValidateAccounts(accounts);
        WriteEncrypted(MultipleAccountsPrefix + JsonSerializer.Serialize(accounts), file);
    }

    private static void WriteEncrypted(string value, string? file)
    {
        var path = file ?? PathName;
        var bytes = Encoding.UTF8.GetBytes(value);
        byte[] encrypted;
        try { encrypted = ProtectedData.Protect(bytes, null, DataProtectionScope.CurrentUser); }
        finally { CryptographicOperations.ZeroMemory(bytes); }
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        var temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try { File.WriteAllBytes(temp, encrypted); File.Move(temp, path, true); }
        finally { if (File.Exists(temp)) File.Delete(temp); }
    }

    public static string? Load(string? file = null) => LoadCredential(file)?.Cookie;

    public static StoredCredential? LoadCredential(string? file = null)
    {
        var (saved, legacy) = LoadAccounts(file);
        return saved.Accounts.FirstOrDefault(account => account.Mid == saved.ActiveMid)?.Credential ?? legacy;
    }

    internal static (SavedBiliAccounts Saved, StoredCredential? Legacy) LoadAccounts(string? file = null)
    {
        var path = file ?? PathName;
        var empty = new SavedBiliAccounts(null, []);
        if (!File.Exists(path)) return (empty, null);
        var bytes = ProtectedData.Unprotect(File.ReadAllBytes(path), null, DataProtectionScope.CurrentUser);
        try
        {
            var value = Encoding.UTF8.GetString(bytes);
            if (value.StartsWith(MultipleAccountsPrefix, StringComparison.Ordinal))
            {
                var stored = JsonSerializer.Deserialize<SavedBiliAccounts>(value[MultipleAccountsPrefix.Length..]);
                ValidateAccounts(stored);
                return (stored!, null);
            }
            var credential = value.StartsWith(SingleAccountPrefix, StringComparison.Ordinal)
                ? JsonSerializer.Deserialize<StoredCredential>(value[SingleAccountPrefix.Length..])
                : new StoredCredential(value, null);
            if (!ValidCredential(credential)) throw new InvalidDataException("保存的登录信息格式无效。");
            return (empty, credential);
        }
        finally { CryptographicOperations.ZeroMemory(bytes); }
    }

    private static bool ValidCredential(StoredCredential? credential) =>
        credential is not null && !string.IsNullOrWhiteSpace(credential.Cookie) && !credential.Cookie.Contains('\r') && !credential.Cookie.Contains('\n');

    private static void ValidateAccounts(SavedBiliAccounts? saved)
    {
        if (saved?.Accounts is not { } accounts ||
            accounts.Any(account => account is null || account.Mid <= 0 || string.IsNullOrWhiteSpace(account.Name) || !ValidCredential(account.Credential)) ||
            accounts.Select(account => account.Mid).Distinct().Count() != accounts.Count ||
            saved.ActiveMid is long mid && !accounts.Any(account => account.Mid == mid))
            throw new InvalidDataException("保存的登录信息格式无效。");
    }

    public static void Delete(string? file = null) { var path = file ?? PathName; if (File.Exists(path)) File.Delete(path); }
}
