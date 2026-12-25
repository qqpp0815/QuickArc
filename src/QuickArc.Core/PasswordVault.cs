using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace QuickArc.Core;

public sealed class PasswordVaultEntry
{
    public string Label { get; set; } = "";
    public string Password { get; set; } = "";
    public DateTime LastUsedUtc { get; set; } = DateTime.UtcNow;
}

// Opt-in DPAPI-protected password book (CurrentUser scope, LRU cap 20, zero plaintext on disk).
public sealed class PasswordVault
{
    public const int MaxEntries = 20;
    private readonly string _vaultPath;
    private readonly List<PasswordVaultEntry> _entries = new();

    public PasswordVault(string? vaultPath = null)
    {
        _vaultPath = vaultPath ?? Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
            "QuickArc",
            "vault.dat");
        Load();
    }

    public IReadOnlyList<PasswordVaultEntry> Entries => _entries;

    public string VaultPath => _vaultPath;

    public void AddOrTouch(string password, string label = "")
    {
        if (string.IsNullOrEmpty(password)) return;

        var existing = _entries.FirstOrDefault(e => e.Password == password);
        if (existing is not null)
        {
            existing.LastUsedUtc = DateTime.UtcNow;
            if (!string.IsNullOrWhiteSpace(label)) existing.Label = label;
        }
        else
        {
            _entries.Insert(0, new PasswordVaultEntry
            {
                Label = string.IsNullOrWhiteSpace(label) ? $"密码 #{_entries.Count + 1}" : label,
                Password = password,
                LastUsedUtc = DateTime.UtcNow
            });
        }

        _entries.Sort((a, b) => b.LastUsedUtc.CompareTo(a.LastUsedUtc));
        if (_entries.Count > MaxEntries)
        {
            _entries.RemoveRange(MaxEntries, _entries.Count - MaxEntries);
        }
        Save();
    }

    public void Remove(PasswordVaultEntry entry)
    {
        if (_entries.Remove(entry)) Save();
    }

    public void Clear()
    {
        _entries.Clear();
        if (File.Exists(_vaultPath)) File.Delete(_vaultPath);
    }

    public List<string> GetCandidates()
    {
        return _entries
            .OrderByDescending(e => e.LastUsedUtc)
            .Select(e => e.Password)
            .Distinct()
            .ToList();
    }

    private void Load()
    {
        _entries.Clear();
        if (!File.Exists(_vaultPath)) return;
        try
        {
            byte[] cipher = File.ReadAllBytes(_vaultPath);
            byte[] plain = ProtectedData.Unprotect(cipher, null, DataProtectionScope.CurrentUser);
            try
            {
                string json = Encoding.UTF8.GetString(plain);
                var loaded = JsonSerializer.Deserialize<List<PasswordVaultEntry>>(json);
                if (loaded is not null) _entries.AddRange(loaded.Take(MaxEntries));
            }
            finally
            {
                CryptographicOperations.ZeroMemory(plain);
            }
        }
        catch
        {
            // Ignore unreadable/corrupt vault file from another user/profile.
        }
    }

    private void Save()
    {
        Directory.CreateDirectory(Path.GetDirectoryName(_vaultPath)!);
        byte[] plain = Encoding.UTF8.GetBytes(JsonSerializer.Serialize(_entries));
        try
        {
            byte[] cipher = ProtectedData.Protect(plain, null, DataProtectionScope.CurrentUser);
            File.WriteAllBytes(_vaultPath, cipher);
        }
        finally
        {
            CryptographicOperations.ZeroMemory(plain);
        }
    }
}
